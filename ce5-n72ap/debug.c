#include "n72ap.h"
#include <nkintr.h>
#include <oal_memory.h>
#include "boot-font.h"

#define GLYPH_WIDTH    8u
#define GLYPH_HEIGHT   8u
#define LINE_HEIGHT   10u
#define TEXT_TOP       8u
#define LAST_LINE     (TEXT_TOP + ((N72_LCD_HEIGHT - TEXT_TOP) / LINE_HEIGHT - 1u) * LINE_HEIGHT)
#define FOREGROUND    0x00FFFFFFu
#define BACKGROUND    0x00000000u

static volatile DWORD *framebuffer;
static BOOL lcdClaimed;
static BOOL bootSplash;
static unsigned int column;
static unsigned int line;

static BOOL DrawBootSplash(void)
{
    const DWORD *header = (const DWORD *)(N72_ROM_BASE + N72_SPLASH_OFFSET);
    DWORD address = header[1];
    const unsigned int pixels = N72_LCD_WIDTH * N72_LCD_HEIGHT;
    unsigned int pixel;
    const DWORD *splash;
    if (address < N72_ROM_BASE || (address & 3u))
        return FALSE;
    splash = (const DWORD *)address;
    if (header[0] == N72_SPLASH_INDEXED && address <= N72_ROM_LIMIT - (256 * sizeof(DWORD) + pixels)) {
        const BYTE *indices = (const BYTE *)(splash + 256);
        for (pixel = 0; pixel < pixels; ++pixel)
            framebuffer[pixel] = splash[indices[pixel]];
    } else if (header[0] == N72_SPLASH_MAGIC && address <= N72_ROM_LIMIT - pixels * sizeof(DWORD)) {
        for (pixel = 0; pixel < pixels; ++pixel)
            framebuffer[pixel] = splash[pixel];
    } else {
        return FALSE;
    }
    N72DrainWrites();
    return TRUE;
}

void N72ClearBootSplash(void)
{
    unsigned int pixel;
    if (!bootSplash || lcdClaimed)
        return;
    bootSplash = FALSE;
    for (pixel = 0; pixel < N72_LCD_WIDTH * N72_LCD_HEIGHT; ++pixel)
        framebuffer[pixel] = BACKGROUND;
    N72DrainWrites();
}

void OEMInitDebugSerial(void)
{
    unsigned int pixel;

    if (framebuffer != NULL)
        return;

    N72RemoveBootIdentity();
    framebuffer = OALPAtoVA(N72_FRAMEBUFFER_PA, FALSE);
    if (framebuffer == NULL)
        return;

    line = TEXT_TOP;
    bootSplash = DrawBootSplash();
    if (bootSplash)
        return;
    for (pixel = TEXT_TOP * N72_LCD_WIDTH; pixel < N72_LCD_HEIGHT * N72_LCD_WIDTH; ++pixel)
        framebuffer[pixel] = BACKGROUND;
    N72Log("N72AP CE 5.0\r\n");
    N72DrainWrites();
}

static void NewLine(void)
{
    unsigned int pixel;
    unsigned int lastLineStart = LAST_LINE * N72_LCD_WIDTH;

    column = 0;
    if (line < LAST_LINE) {
        line += LINE_HEIGHT;
        return;
    }
    for (pixel = TEXT_TOP * N72_LCD_WIDTH; pixel < lastLineStart; ++pixel)
        framebuffer[pixel] = framebuffer[pixel + LINE_HEIGHT * N72_LCD_WIDTH];
    for (; pixel < lastLineStart + LINE_HEIGHT * N72_LCD_WIDTH; ++pixel)
        framebuffer[pixel] = BACKGROUND;
}

static void DrawGlyph(BYTE ch)
{
    const BYTE *glyph = bootFont[ch - ' '];
    volatile DWORD *pixel = framebuffer + line * N72_LCD_WIDTH + column;
    unsigned int x, y;

    for (y = 0; y < GLYPH_HEIGHT; ++y) {
        for (x = 0; x < GLYPH_WIDTH; ++x)
            pixel[x] = (glyph[y] & (1u << x)) ? FOREGROUND : BACKGROUND;
        pixel += N72_LCD_WIDTH;
    }
    column += GLYPH_WIDTH;
}

void N72ClaimLcd(void)
{
    BOOL interruptsEnabled = INTERRUPTS_ENABLE(FALSE);
    lcdClaimed = TRUE;
    N72DrainWrites();
    INTERRUPTS_ENABLE(interruptsEnabled);
}

void OEMWriteDebugByte(BYTE ch)
{
    BOOL interruptsEnabled = INTERRUPTS_ENABLE(FALSE);
    if (framebuffer == NULL || lcdClaimed || bootSplash) {
        INTERRUPTS_ENABLE(interruptsEnabled);
        return;
    }

    switch (ch) {
    case '\r':
        column = 0;
        break;
    case '\n':
        NewLine();
        break;
    case '\t':
        ch = ' ';
        /* Fall through. */
    default:
        if (ch >= ' ') {
            if (column == N72_LCD_WIDTH)
                NewLine();
            DrawGlyph(ch <= '~' ? ch : '?');
        }
        break;
    }
    INTERRUPTS_ENABLE(interruptsEnabled);
}

int OEMReadDebugByte(void)
{
    return OEM_DEBUG_READ_NODATA;
}

void N72Log(const char *message)
{
    while (*message != '\0')
        OEMWriteDebugByte((BYTE)*message++);
}

void N72LogHex(DWORD value)
{
    static const char digits[] = "0123456789ABCDEF";
    int shift;

    N72Log("0x");
    for (shift = 28; shift >= 0; shift -= 4)
        OEMWriteDebugByte((BYTE)digits[(value >> shift) & 0xFu]);
}
