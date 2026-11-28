#include "zephyr2.h"
#include <pkfuncs.h>

#define SPI4_PA        0x3E100000u
#define GPIO_PA        0x3CF00000u
#define SPI_CLOCK_HZ   24000000u
#define SPI_CONTROL    0x00u
#define SPI_SETUP      0x04u
#define SPI_STATUS     0x08u
#define SPI_PIN        0x0Cu
#define SPI_TX         0x10u
#define SPI_RX         0x20u
#define SPI_DIVIDER    0x30u
#define SPI_RX_COUNT   0x34u
#define SPI_WORD_DELAY 0x38u
#define SPI_TX_COUNT   0x4Cu
#define SPI_ENABLE     0x01u
#define SPI_FIFO_RESET 0x0Cu
#define SPI_MODE3      0x401Eu
#define SPI_PIO        0x20u
#define SPI_TRANSFER   0x200180u
#define SPI_STATUS_W1C 0x40000Fu
#define SPI_FIFO_WORDS 16u
#define SPI_STALL_MS   30u
#define GPIO_FSEL      0x1E0u
#define GPIO_DATA      0x04u
#define GPIO_BANK_SIZE 0x20u
#define TOUCH_ATN_PIN  85u
#define TOUCH_RESET    86u
#define TOUCH_CS       87u

static volatile DWORD *spi;
static volatile DWORD *gpio;
static HANDLE stopEvent;
static DWORD counterTicksPerUs;

#define SPI_REG(offset) spi[(offset) / sizeof(DWORD)]
#define GPIO_REG(offset) gpio[(offset) / sizeof(DWORD)]

static volatile DWORD *MapRegisters(DWORD address)
{
    const DWORD size = 0x1000;
    void *mapped = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
    if (mapped == NULL)
        return NULL;
    if (!VirtualCopy(mapped, (void *)(address >> 8), size,
                     PAGE_PHYSICAL | PAGE_NOCACHE | PAGE_READWRITE)) {
        VirtualFree(mapped, 0, MEM_RELEASE);
        return NULL;
    }
    return mapped;
}

static void ConfigurePin(DWORD pin, DWORD function)
{
    GPIO_REG(GPIO_FSEL) = ((pin >> 3) << 16) | ((pin & 7) << 8) | function;
}

static void SetChipSelect(BOOL active)
{
    ConfigurePin(TOUCH_CS, active ? 0xE : 0xF);
}

void TouchSpiReset(BOOL asserted)
{
    ConfigurePin(TOUCH_RESET, asserted ? 0xF : 0xE);
}

BOOL TouchSpiOpen(HANDLE stop)
{
    LARGE_INTEGER frequency;
    stopEvent = stop;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart < 1000000)
        return FALSE;
    counterTicksPerUs = (DWORD)(frequency.QuadPart / 1000000);
    spi = MapRegisters(SPI4_PA);
    gpio = MapRegisters(GPIO_PA);
    if (gpio == NULL || spi == NULL) {
        TouchSpiClose();
        return FALSE;
    }
    SetChipSelect(FALSE);
    ConfigurePin(TOUCH_ATN_PIN, 0);
    return TRUE;
}

void TouchSpiClose(void)
{
    if (spi != NULL && gpio != NULL) {
        SetChipSelect(FALSE);
        TouchSpiReset(TRUE);
        SPI_REG(SPI_CONTROL) = 0;
    }
    if (spi != NULL)
        VirtualFree((void *)spi, 0, MEM_RELEASE);
    if (gpio != NULL)
        VirtualFree((void *)gpio, 0, MEM_RELEASE);
    spi = gpio = NULL;
}

BOOL TouchSpiDataReady(void)
{
    DWORD state = GPIO_REG((TOUCH_ATN_PIN >> 3) * GPIO_BANK_SIZE + GPIO_DATA);
    return (state & (1u << (TOUCH_ATN_PIN & 7u))) == 0;
}

BOOL TouchSpiPause(DWORD milliseconds)
{
    return WaitForSingleObject(stopEvent, milliseconds) == WAIT_TIMEOUT;
}

void TouchSpiDelay(DWORD microseconds)
{
    LARGE_INTEGER started, now;
    DWORD ticks = microseconds * counterTicksPerUs;
    if (!QueryPerformanceCounter(&started))
        return;
    do {
        if (!QueryPerformanceCounter(&now))
            return;
    } while ((DWORD)(now.QuadPart - started.QuadPart) < ticks);
}

BOOL TouchSpiTransfer(const BYTE *transmit, BYTE *receive, DWORD size,
                      DWORD frequency, DWORD holdMilliseconds)
{
    DWORD sent, read = 0;
    DWORD idlePolls = 0, idleSince = 0;
    BOOL complete;

    if (size == 0 || size > Z2_MAX_FIRMWARE || !TouchSpiPause(0))
        return FALSE;

    SPI_REG(SPI_SETUP) = SPI_MODE3;
    SPI_REG(SPI_PIN) = 2;
    SPI_REG(SPI_DIVIDER) = (SPI_CLOCK_HZ + frequency - 1) / frequency;
    SPI_REG(SPI_WORD_DELAY) = 0;
    SPI_REG(SPI_STATUS) = SPI_STATUS_W1C;
    SPI_REG(SPI_CONTROL) = SPI_ENABLE;
    SetChipSelect(TRUE);
    TouchSpiDelay(10);

    SPI_REG(SPI_CONTROL) = SPI_ENABLE | SPI_FIFO_RESET;
    SPI_REG(SPI_RX_COUNT) = size;
    SPI_REG(SPI_TX_COUNT) = size;
    SPI_REG(SPI_SETUP) = SPI_MODE3 | SPI_PIO;
    for (sent = 0; sent < size && sent < SPI_FIFO_WORDS; ++sent)
        SPI_REG(SPI_TX) = transmit[sent];
    SPI_REG(SPI_SETUP) = SPI_MODE3 | SPI_PIO | SPI_TRANSFER;

    while (read < size) {
        DWORD status = SPI_REG(SPI_STATUS);
        DWORD available = (status >> 11) & 31u;
        DWORD queued = (status >> 6) & 31u;
        DWORD room, inFlight, i;

        if (available > sent - read || queued > SPI_FIFO_WORDS)
            break;
        for (i = 0; i < available; ++i) {
            BYTE value = (BYTE)SPI_REG(SPI_RX);
            if (receive != NULL)
                receive[read] = value;
            ++read;
        }
        inFlight = sent - read;
        room = SPI_FIFO_WORDS - queued;
        if (room > SPI_FIFO_WORDS - inFlight)
            room = SPI_FIFO_WORDS - inFlight;
        if (room > size - sent)
            room = size - sent;
        for (i = 0; i < room; ++i)
            SPI_REG(SPI_TX) = transmit[sent++];

        if (available != 0 || room != 0) {
            idlePolls = 0;
        } else {
            if (idlePolls++ == 0)
                idleSince = GetTickCount();
            if ((idlePolls & 127u) == 0 &&
                (GetTickCount() - idleSince >= SPI_STALL_MS || !TouchSpiPause(0)))
                break;
        }
    }
    SPI_REG(SPI_SETUP) = SPI_MODE3;
    SPI_REG(SPI_STATUS) = SPI_STATUS_W1C;
    complete = read == size && TouchSpiPause(holdMilliseconds);
    TouchSpiDelay(10);
    SetChipSelect(FALSE);
    return complete;
}
