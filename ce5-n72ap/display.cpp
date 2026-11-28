#define DDI 1
#include "n72ap.h"
#include <pkfuncs.h>
#include <winddi.h>
#include <gpe.h>

#ifndef N72_DISPLAY_DPI
#define N72_DISPLAY_DPI 160
#endif

static const DWORD stride = N72_LCD_WIDTH * sizeof(DWORD);
static const DWORD framebufferSize = stride * N72_LCD_HEIGHT;
static ULONG colorMasks[] = { 0x00FF0000, 0x0000FF00, 0x000000FF };

class N72Display : public GPE
{
public:
    N72Display();
    ~N72Display();

    int NumModes() { return 1; }
    SCODE GetModeInfo(GPEMode *mode, int modeId);
    SCODE SetMode(int modeId, HPALETTE *palette);
    BOOL GetScreenDimensions(GPEScreenProps *properties);
    SCODE AllocSurface(GPESurf **surface, int width, int height, EGPEFormat format, int flags);
    SCODE BltPrepare(GPEBltParms *parameters);
    SCODE BltComplete(GPEBltParms *) { return S_OK; }
    SCODE Line(GPELineParms *parameters, EGPEPhase phase);
    SCODE SetPalette(const PALETTEENTRY *, USHORT, USHORT) { return S_OK; }
    // GWES can track a pointer without drawing a cursor on the LCD.
    SCODE SetPointerShape(GPESurf *, GPESurf *, int, int, int, int) { return S_OK; }
    SCODE MovePointer(int, int) { return S_OK; }
    int InVBlank() { return FALSE; }

private:
    GPEMode mode;
    void *mapping;
    BOOL lcdClaimed;
};

N72Display::N72Display() : mapping(NULL), lcdClaimed(FALSE)
{
    mode.modeId = 0;
#ifdef N72_PORTRAIT
    mode.width = N72_LCD_WIDTH;
    mode.height = N72_LCD_HEIGHT;
    m_iRotate = DMDO_0;
#else
    mode.width = N72_LCD_HEIGHT;
    mode.height = N72_LCD_WIDTH;
    m_iRotate = DMDO_90;
#endif
    mode.Bpp = 32;
    mode.frequency = 60;
    mode.format = gpe32Bpp;
    m_pMode = &mode;
    m_nScreenWidth = mode.width;
    m_nScreenHeight = mode.height;
    m_nScreenWidthSave = N72_LCD_WIDTH;
    m_nScreenHeightSave = N72_LCD_HEIGHT;
}

N72Display::~N72Display()
{
    delete m_pPrimarySurface;
    if (mapping != NULL)
        VirtualFree(mapping, 0, MEM_RELEASE);
}

SCODE N72Display::GetModeInfo(GPEMode *output, int modeId)
{
    if (output == NULL || modeId != mode.modeId)
        return E_INVALIDARG;
    *output = mode;
    return S_OK;
}

SCODE N72Display::SetMode(int modeId, HPALETTE *palette)
{
    if (modeId != mode.modeId)
        return E_INVALIDARG;

    if (m_pPrimarySurface == NULL) {
        void *bits = VirtualAlloc(NULL, framebufferSize, MEM_RESERVE, PAGE_NOACCESS);
        if (bits == NULL)
            return E_OUTOFMEMORY;
        if (!VirtualCopy(bits, (void *)(N72_FRAMEBUFFER_PA >> 8), framebufferSize,
                         PAGE_PHYSICAL | PAGE_READWRITE | PAGE_NOCACHE)) {
            RETAILMSG(1, (L"N72AP LCD mapping failed (%d)\r\n", GetLastError()));
            VirtualFree(bits, 0, MEM_RELEASE);
            return E_FAIL;
        }
        GPESurf *surface = new GPESurf(N72_LCD_WIDTH, N72_LCD_HEIGHT, bits, stride, mode.format);
        if (surface == NULL) {
            VirtualFree(bits, 0, MEM_RELEASE);
            return E_OUTOFMEMORY;
        }
        // GPE rotates drawing coordinates over the panel's native pitch.
        surface->SetRotation(mode.width, mode.height, m_iRotate);
        m_pPrimarySurface = surface;
        mapping = bits;
    }

    if (palette != NULL) {
        *palette = EngCreatePalette(PAL_BITFIELDS, 0, NULL, colorMasks[0], colorMasks[1], colorMasks[2]);
        if (*palette == NULL)
            return E_OUTOFMEMORY;
    }
    if (!lcdClaimed) {
        RETAILMSG(1, (L"N72AP LCD: %dx%d, 32 bpp\r\n", mode.width, mode.height));
        if (!KernelIoControl(N72_IOCTL_CLAIM_LCD, NULL, 0, NULL, 0, NULL)) {
            RETAILMSG(1, (L"N72AP LCD handoff failed (%d)\r\n", GetLastError()));
            return E_FAIL;
        }
        lcdClaimed = TRUE;
        ZeroMemory(mapping, framebufferSize);
    }
    return S_OK;
}

BOOL N72Display::GetScreenDimensions(GPEScreenProps *properties)
{
    if (properties == NULL)
        return FALSE;
    properties->ulHorzSize = m_iRotate == DMDO_0 ? 49 : 74;
    properties->ulVertSize = m_iRotate == DMDO_0 ? 74 : 49;
    properties->ulLogPixelsX = N72_DISPLAY_DPI;
    properties->ulLogPixelsY = N72_DISPLAY_DPI;
    properties->ulAspectX = 1;
    properties->ulAspectY = 1;
    properties->ulAspectXY = 1;
    return TRUE;
}

SCODE N72Display::AllocSurface(GPESurf **output, int width, int height, EGPEFormat format, int flags)
{
    *output = NULL;
    if (flags & GPE_REQUIRE_VIDEO_MEMORY)
        return E_OUTOFMEMORY;
    GPESurf *surface = new GPESurf(width, height, format);
    if (surface == NULL || surface->Buffer() == NULL) {
        delete surface;
        return E_OUTOFMEMORY;
    }
    *output = surface;
    return S_OK;
}

SCODE N72Display::BltPrepare(GPEBltParms *parameters)
{
    if (m_iRotate != DMDO_0 &&
        (parameters->pDst == m_pPrimarySurface || parameters->pSrc == m_pPrimarySurface))
        parameters->pBlt = &GPE::EmulatedBltRotate;
    else
        parameters->pBlt = &GPE::EmulatedBlt;
    return S_OK;
}

SCODE N72Display::Line(GPELineParms *parameters, EGPEPhase phase)
{
    if (phase != gpeComplete)
        parameters->pLine = &GPE::EmulatedLine;
    return S_OK;
}

GPE *GetGPE()
{
    static N72Display *display;
    if (display == NULL)
        display = new N72Display;
    return display;
}

BOOL DisplayInit(LPCTSTR, DWORD)
{
    return GetGPE() != NULL;
}

BOOL APIENTRY GPEEnableDriver(ULONG version, ULONG size, DRVENABLEDATA *data, ENGCALLBACKS *callbacks);

BOOL DrvEnableDriver(ULONG version, ULONG size, DRVENABLEDATA *data, ENGCALLBACKS *callbacks)
{
    return GPEEnableDriver(version, size, data, callbacks);
}

ULONG *APIENTRY DrvGetMasks(DHPDEV)
{
    return colorMasks;
}

void RegisterDDHALAPI() {}

EXTERN_C BOOL HALInit()
{
    return FALSE;
}
