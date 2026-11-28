#include "../n72ap.h"
#include "zephyr2.h"
#include <tchddi.h>

#define FIRMWARE_PATH L"\\Windows\\z2-n72.bin"
#define CALIBRATION_PATH L"\\Windows\\z2-n72-cal.bin"
#define LOW_RATE 50
#define HIGH_RATE 100
#define PIXEL_SCALE 4

static HANDLE worker;
static HANDLE stopEvent;
static PFN_TOUCH_PANEL_CALLBACK reportSample;
static volatile LONG highRate;
static volatile LONG suspended;

static BYTE *ReadBlob(LPCWSTR path, DWORD limit, DWORD *size)
{
    BYTE *data = NULL;
    DWORD length, received;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;

    length = GetFileSize(file, NULL);
    if (length != 0 && length <= limit) {
        data = LocalAlloc(LMEM_FIXED, length);
        if (data != NULL && (!ReadFile(file, data, length, &received, NULL) || received != length)) {
            LocalFree(data);
            data = NULL;
        }
    }
    CloseHandle(file);
    if (data != NULL)
        *size = length;
    return data;
}

static INT ScaleCoordinate(INT coordinate, DWORD extent, DWORD pixels)
{
    if (coordinate <= 0)
        return 0;
    if ((DWORD)coordinate >= extent)
        return (pixels - 1) * PIXEL_SCALE;
    return coordinate * (pixels - 1) * PIXEL_SCALE / extent;
}

static void ReportContact(const Z2Controller *controller, const Z2Contact *contact, BOOL wasDown)
{
    TOUCH_PANEL_SAMPLE_FLAGS flags = TouchSampleValidFlag | TouchSampleIsCalibratedFlag;
    /* Native portrait Y is inverted by Zephyr2 and becomes landscape X. */
#ifdef N72_PORTRAIT
    INT x = ScaleCoordinate(contact->x, controller->sensorWidth, N72_LCD_WIDTH);
    INT y = (N72_LCD_HEIGHT - 1) * PIXEL_SCALE -
            ScaleCoordinate(contact->y, controller->sensorHeight, N72_LCD_HEIGHT);
#else
    INT x = ScaleCoordinate(contact->y, controller->sensorHeight, N72_LCD_HEIGHT);
    INT y = ScaleCoordinate(contact->x, controller->sensorWidth, N72_LCD_WIDTH);
#endif
    if (contact->down)
        flags |= TouchSampleDownFlag;
    if (wasDown)
        flags |= TouchSamplePreviousDownFlag;
    reportSample(flags, x, y);
}

static void PollController(Z2Controller *controller)
{
    Z2Contact contact = { 0 };
    DWORD errors = 0;
    BOOL prime = TRUE;
    do {
        if (suspended) {
            if (contact.down) {
                contact.down = FALSE;
                ReportContact(controller, &contact, TRUE);
            }
            prime = TRUE;
        } else if (prime || TouchSpiDataReady()) {
            BOOL wasDown = contact.down;
            Z2FrameResult result = Z2ReadContact(controller, &contact);
            prime = FALSE;
            if (result == Z2_FRAME_ERROR) {
                if (++errors >= 4 && wasDown) {
                    contact.down = FALSE;
                    ReportContact(controller, &contact, TRUE);
                }
            } else {
                errors = 0;
                if (result == Z2_FRAME_VALID && (contact.down || wasDown))
                    ReportContact(controller, &contact, wasDown);
            }
        }
    } while (TouchSpiPause(1000 / (highRate ? HIGH_RATE : LOW_RATE)));
}

static DWORD WINAPI TouchWorker(void *context)
{
    Z2Controller controller;
    DWORD firmwareSize = 0, calibrationSize = 0;
    BYTE *firmware = ReadBlob(FIRMWARE_PATH, Z2_MAX_FIRMWARE, &firmwareSize);
    BYTE *calibration = ReadBlob(CALIBRATION_PATH, Z2_MAX_CALIBRATION, &calibrationSize);
    BOOL opened = FALSE, ready = FALSE;

    if (firmware != NULL && calibration != NULL) {
        opened = TouchSpiOpen((HANDLE)context);
        if (opened)
            ready = Z2Boot(&controller, firmware, firmwareSize, calibration, calibrationSize);
    }
    if (firmware != NULL)
        LocalFree(firmware);
    if (calibration != NULL)
        LocalFree(calibration);

    if (ready) {
        RETAILMSG(1, (L"N72AP Zephyr2 ready (%u x %u)\r\n",
                       controller.sensorWidth, controller.sensorHeight));
        PollController(&controller);
    } else {
        RETAILMSG(1, (L"N72AP Zephyr2 startup failed\r\n"));
    }
    if (opened)
        TouchSpiClose();
    return ready ? 0 : 1;
}

BOOL TouchPanelEnable(PFN_TOUCH_PANEL_CALLBACK callback)
{
    if (callback == NULL)
        return FALSE;
    if (worker != NULL) {
        if (WaitForSingleObject(worker, 0) != WAIT_OBJECT_0)
            return FALSE;
        TouchPanelDisable();
    }
    stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (stopEvent == NULL)
        return FALSE;
    reportSample = callback;
    worker = CreateThread(NULL, 0, TouchWorker, stopEvent, 0, NULL);
    if (worker == NULL) {
        CloseHandle(stopEvent);
        stopEvent = NULL;
        return FALSE;
    }
    return TRUE;
}

VOID TouchPanelDisable(VOID)
{
    if (worker == NULL)
        return;
    SetEvent(stopEvent);
    if (WaitForSingleObject(worker, 1500) == WAIT_OBJECT_0) {
        CloseHandle(worker);
        CloseHandle(stopEvent);
        worker = stopEvent = NULL;
        reportSample = NULL;
    }
}

BOOL TouchPanelGetDeviceCaps(INT id, LPVOID output)
{
    if (output == NULL)
        return FALSE;
    if (id == TPDC_SAMPLE_RATE_ID) {
        struct TPDC_SAMPLE_RATE *rate = output;
        rate->SamplesPerSecondLow = LOW_RATE;
        rate->SamplesPerSecondHigh = HIGH_RATE;
        rate->CurrentSampleRateSetting = highRate;
        return TRUE;
    }
    if (id == TPDC_CALIBRATION_POINT_COUNT_ID) {
        struct TPDC_CALIBRATION_POINT_COUNT *count = output;
        count->flags = 0;
        count->cCalibrationPoints = 0;
        return TRUE;
    }
    return FALSE;
}

BOOL TouchPanelSetMode(INT mode, LPVOID input)
{
    UNREFERENCED_PARAMETER(input);
    switch (mode) {
    case TPSM_SAMPLERATE_HIGH_ID:
    case TPSM_SAMPLERATE_LOW_ID:
        InterlockedExchange((LONG *)&highRate, mode == TPSM_SAMPLERATE_HIGH_ID);
        return TRUE;
    case TPSM_PRIORITY_HIGH_ID:
    case TPSM_PRIORITY_NORMAL_ID:
        return worker != NULL && SetThreadPriority(worker,
            mode == TPSM_PRIORITY_HIGH_ID ? THREAD_PRIORITY_ABOVE_NORMAL : THREAD_PRIORITY_NORMAL);
    default:
        return FALSE;
    }
}

VOID TouchPanelPowerHandler(BOOL off)
{
    InterlockedExchange((LONG *)&suspended, off);
}

BOOL TouchPanelReadCalibrationPoint(INT *x, INT *y)
{
    UNREFERENCED_PARAMETER(x);
    UNREFERENCED_PARAMETER(y);
    return FALSE;
}

VOID TouchPanelReadCalibrationAbort(VOID) {}

BOOL TouchPanelSetCalibration(INT32 count, INT32 *x, INT32 *y, INT32 *rawX, INT32 *rawY)
{
    UNREFERENCED_PARAMETER(count);
    UNREFERENCED_PARAMETER(x);
    UNREFERENCED_PARAMETER(y);
    UNREFERENCED_PARAMETER(rawX);
    UNREFERENCED_PARAMETER(rawY);
    return FALSE;
}

VOID TouchPanelCalibrateAPoint(INT32 x, INT32 y, INT32 *calibratedX, INT32 *calibratedY)
{
    if (calibratedX != NULL)
        *calibratedX = x;
    if (calibratedY != NULL)
        *calibratedY = y;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved)
{
    UNREFERENCED_PARAMETER(reserved);
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(module);
    return TRUE;
}
