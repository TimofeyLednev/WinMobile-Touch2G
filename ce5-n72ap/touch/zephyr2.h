#ifndef N72_ZEPHYR2_H
#define N72_ZEPHYR2_H

#include <windows.h>

#define Z2_MAX_FIRMWARE 65535u
#define Z2_MAX_CALIBRATION 65535u
#define Z2_PACKET_BYTES 1024u

typedef struct {
    DWORD sensorWidth;
    DWORD sensorHeight;
    DWORD maxPacket;
    BYTE frameToken;
    BOOL alternateToken;
    BOOL frameSynchronized;
    BYTE transmit[Z2_PACKET_BYTES];
    BYTE receive[Z2_PACKET_BYTES];
} Z2Controller;

typedef struct {
    BOOL down;
    BYTE id;
    INT x;
    INT y;
} Z2Contact;

typedef enum { Z2_FRAME_ERROR, Z2_NO_FRAME, Z2_FRAME_VALID } Z2FrameResult;

BOOL Z2Boot(Z2Controller *controller, const BYTE *firmware, DWORD firmwareSize,
            const BYTE *calibration, DWORD calibrationSize);
Z2FrameResult Z2ReadContact(Z2Controller *controller, Z2Contact *contact);

BOOL TouchSpiOpen(HANDLE stop);
void TouchSpiClose(void);
void TouchSpiReset(BOOL asserted);
BOOL TouchSpiDataReady(void);
BOOL TouchSpiPause(DWORD milliseconds);
void TouchSpiDelay(DWORD microseconds);
BOOL TouchSpiTransfer(const BYTE *transmit, BYTE *receive, DWORD size,
                      DWORD frequency, DWORD holdMilliseconds);

#endif
