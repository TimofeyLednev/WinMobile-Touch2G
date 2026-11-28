#include "n72ap.h"
#include <nkintr.h>
#include <oal_memory.h>
#include <oal_nkxp.h>
#include <oal_rtc.h>

#define TIMER_COUNTER_HIGH    0x0080u
#define TIMER_COUNTER_LOW     0x0084u
#define TIMER_COUNTER_CTL     0x0088u
#define TIMER_IRQ_LATCH       0x0118u
#define TIMER_IRQ_STATUS      0x10000u
#define TIMER4_CONFIG         0x00A0u
#define TIMER4_STATE          0x00A4u
#define TIMER4_PERIOD         0x00A8u
#define TIMER4_COMPARE2       0x00ACu
#define TIMER4_PRESCALER      0x00B0u
#define TIMER4_IRQ_COMPARE    0x01000000u
#define TIMER4_IRQ_SECONDARY  0x02000000u
#define TIMER4_IRQ_MASK       (TIMER4_IRQ_COMPARE | TIMER4_IRQ_SECONDARY)
#define TIMER4_IRQ_ENABLE     0x7000u
#define TIMER4_FIXED_DIV2     0x0040u
#define TIMER_STOP            0u
#define TIMER_START           1u
#define TIMER_LOAD            2u
#define TICKS_PER_SECOND      100u
#define FILETIME_TICKS_PER_MS 10000u

static volatile DWORD *timer;
static DWORD counterHz;
static ULONGLONG counterAtBoot;
static BOOL firstTick;
/* CE 5.0 expects local time at the RTC interface. */
static ULONGLONG rtcFileTime = N72_BOOT_FILETIME;
static ULONGLONG rtcSetAt;
static ULONGLONG rtcAlarm;

#define TIMER_REG(offset) timer[(offset) / sizeof(DWORD)]

static ULONGLONG ReadCounter(void)
{
    DWORD high;
    DWORD low;

    do {
        high = TIMER_REG(TIMER_COUNTER_HIGH);
        low = TIMER_REG(TIMER_COUNTER_LOW);
    } while (high != TIMER_REG(TIMER_COUNTER_HIGH));

    return ((ULONGLONG)high << 32) | low;
}

DWORD N72AcknowledgeTimer(void)
{
    DWORD status = TIMER_REG(TIMER_IRQ_STATUS);
    DWORD pending = status & TIMER4_IRQ_MASK;

    (void)TIMER_REG(TIMER_IRQ_LATCH);
    if (pending != 0)
        TIMER_REG(TIMER_COUNTER_CTL) |= pending;
    TIMER_REG(TIMER_IRQ_LATCH) = status;
    return status;
}

static BOOL QueryFrequency(LARGE_INTEGER *frequency)
{
    if (frequency == NULL)
        return FALSE;
    frequency->QuadPart = counterHz;
    return TRUE;
}

static BOOL QueryCounter(LARGE_INTEGER *result)
{
    if (result == NULL)
        return FALSE;
    result->QuadPart = (LONGLONG)(ReadCounter() - counterAtBoot);
    return TRUE;
}

BOOL N72StartTimer(void)
{
    const volatile DWORD *chipInfo;
    DWORD attempt;
    DWORD inputHz;
    ULONGLONG initial;

    timer = OALPAtoVA(N72_TIMER_PA, FALSE);
    chipInfo = OALPAtoVA(N72_CHIP_INFO_PA, FALSE);
    if (timer == NULL || chipInfo == NULL)
        return FALSE;

    /* OpeniBoot enables the timer clock and the free-running counter. */
    inputHz = (*chipInfo & 1u) ? 24000000u : 12000000u;
    initial = ReadCounter();
    for (attempt = 0; attempt < 1024; ++attempt) {
        counterAtBoot = ReadCounter();
        if (counterAtBoot != initial)
            break;
    }
    if (attempt == 1024)
        return FALSE;

    counterHz = inputHz / 2u;
    pQueryPerformanceFrequency = QueryFrequency;
    pQueryPerformanceCounter = QueryCounter;

    TIMER_REG(TIMER4_STATE) = TIMER_STOP;
    N72AcknowledgeTimer();
    TIMER_REG(TIMER4_CONFIG) = TIMER4_IRQ_ENABLE | TIMER4_FIXED_DIV2;
    TIMER_REG(TIMER4_PERIOD) = counterHz / TICKS_PER_SECOND;
    TIMER_REG(TIMER4_COMPARE2) = 0;
    TIMER_REG(TIMER4_PRESCALER) = 0;
    TIMER_REG(TIMER4_STATE) = TIMER_LOAD;
    TIMER_REG(TIMER4_STATE) = TIMER_START;
    N72DrainWrites();
    return TRUE;
}

DWORD N72WaitForTimerCompare(void)
{
    DWORD started = TIMER_REG(TIMER_COUNTER_LOW);
    DWORD timeout = counterHz / 40u;    /* 25 ms at either board clock rate. */
    DWORD status;
    unsigned int polls = 250000;

    do {
        status = TIMER_REG(TIMER_IRQ_STATUS);
        if (status & TIMER4_IRQ_COMPARE)
            break;
    } while (TIMER_REG(TIMER_COUNTER_LOW) - started < timeout && --polls != 0);

    return status;
}

static ULONGLONG UptimeMilliseconds(void)
{
    if (counterHz == 0)
        return CurMSec;
    return (ReadCounter() - counterAtBoot) / (counterHz / 1000u);
}

UINT32 SC_GetTickCount(void)
{
    return (UINT32)UptimeMilliseconds();
}

static ULONGLONG CurrentFileTime(ULONGLONG uptime)
{
    return rtcFileTime + (uptime - rtcSetAt) * FILETIME_TICKS_PER_MS;
}

BOOL OALIoCtlHalInitRTC(UINT32 code, VOID *input, UINT32 inputSize,
                       VOID *output, UINT32 outputSize, UINT32 *written)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(input);
    UNREFERENCED_PARAMETER(inputSize);
    UNREFERENCED_PARAMETER(output);
    UNREFERENCED_PARAMETER(outputSize);
    if (written != NULL)
        *written = 0;
    return TRUE;
}

BOOL OEMGetRealTime(LPSYSTEMTIME time)
{
    ULARGE_INTEGER value;
    FILETIME fileTime;
    BOOL enabled = INTERRUPTS_ENABLE(FALSE);
    value.QuadPart = CurrentFileTime(UptimeMilliseconds());
    INTERRUPTS_ENABLE(enabled);
    fileTime.dwLowDateTime = value.LowPart;
    fileTime.dwHighDateTime = value.HighPart;
    return KFileTimeToSystemTime(&fileTime, time);
}

BOOL OEMSetRealTime(LPSYSTEMTIME time)
{
    FILETIME fileTime;
    BOOL enabled;
    if (!KSystemTimeToFileTime(time, &fileTime))
        return FALSE;
    enabled = INTERRUPTS_ENABLE(FALSE);
    rtcFileTime = ((ULONGLONG)fileTime.dwHighDateTime << 32) | fileTime.dwLowDateTime;
    rtcSetAt = UptimeMilliseconds();
    INTERRUPTS_ENABLE(enabled);
    return TRUE;
}

BOOL OEMSetAlarmTime(LPSYSTEMTIME time)
{
    FILETIME fileTime;
    BOOL enabled;
    if (!KSystemTimeToFileTime(time, &fileTime))
        return FALSE;
    enabled = INTERRUPTS_ENABLE(FALSE);
    rtcAlarm = ((ULONGLONG)fileTime.dwHighDateTime << 32) | fileTime.dwLowDateTime;
    INTERRUPTS_ENABLE(enabled);
    return TRUE;
}

DWORD N72TimerInterrupt(DWORD status)
{
    ULONGLONG uptime;
    if ((status & TIMER4_IRQ_COMPARE) == 0)
        return SYSINTR_NOP;

    uptime = UptimeMilliseconds();
    CurMSec = (DWORD)uptime;
    if (!firstTick) {
        firstTick = TRUE;
        N72Log("Timer IRQ received\r\n");
    }
    if (rtcAlarm != 0 && CurrentFileTime(uptime) >= rtcAlarm) {
        rtcAlarm = 0;
        return SYSINTR_RTC_ALARM;
    }
    return (INT32)(CurMSec - dwReschedTime) >= 0 ? SYSINTR_RESCHED : SYSINTR_NOP;
}
