#include "n72ap.h"
#include <ceddk.h>
#include <nkintr.h>
#include <pkfuncs.h>
#include <oal_cache.h>
#include <oal_intr.h>
#include <oal_ioctl.h>
#include <oal_memory.h>
#include <oal_rtc.h>

#define VIC_BANKS                2u
#define VIC_BANK_SIZE           32u
#define VIC_PRIORITY_LEVELS     16u
#define VIC_IRQ_STATUS     0x0000u
#define VIC_RAW_STATUS     0x0008u
#define VIC_SELECT         0x000Cu
#define VIC_ENABLE         0x0010u
#define VIC_DISABLE        0x0014u
#define VIC_SOFT_CLEAR     0x001Cu
#define VIC_PRIORITY_MASK  0x0024u
#define VIC_VECTOR_BASE    0x0100u
#define VIC_SLOT_PRIORITY  0x0200u
#define VIC_ACTIVE_VECTOR  0x0F00u
#define VIC_PERIPH_ID0     0x0FE0u
#define VIC_PERIPH_ID1     0x0FE4u
#define PL192_ID            0x192u
#define TIMER_IRQ_BIT      (1u << N72_TIMER_IRQ)

static volatile DWORD *vic[VIC_BANKS];
static BOOL vicReady;
static BOOL irqReported;

#define VIC_REG(bank, offset) vic[(bank)][(offset) / sizeof(DWORD)]

static BOOL PostInit(UINT32 code, VOID *input, UINT32 inputSize,
                     VOID *output, UINT32 outputSize, UINT32 *written)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(input);
    UNREFERENCED_PARAMETER(inputSize);
    UNREFERENCED_PARAMETER(output);
    UNREFERENCED_PARAMETER(outputSize);
    if (written != NULL)
        *written = 0;
    N72Log("HAL post-init\r\n");
    return TRUE;
}

static BOOL InitRegistry(UINT32 code, VOID *input, UINT32 inputSize,
                         VOID *output, UINT32 outputSize, UINT32 *written)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(input);
    UNREFERENCED_PARAMETER(inputSize);
    UNREFERENCED_PARAMETER(output);
    UNREFERENCED_PARAMETER(outputSize);
    if (written != NULL)
        *written = 0;
    N72Log("Registry startup\r\n");
    return TRUE;
}

static BOOL ClaimLcd(UINT32 code, VOID *input, UINT32 inputSize,
                     VOID *output, UINT32 outputSize, UINT32 *written)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(input);
    UNREFERENCED_PARAMETER(inputSize);
    UNREFERENCED_PARAMETER(output);
    UNREFERENCED_PARAMETER(outputSize);
    if (written != NULL)
        *written = 0;
    N72ClaimLcd();
    return TRUE;
}

const OAL_IOCTL_HANDLER g_oalIoCtlTable[] = {
    { IOCTL_HAL_TRANSLATE_IRQ,   0, OALIoCtlHalRequestSysIntr },
    { IOCTL_HAL_REQUEST_SYSINTR, 0, OALIoCtlHalRequestSysIntr },
    { IOCTL_HAL_RELEASE_SYSINTR, 0, OALIoCtlHalReleaseSysIntr },
    { IOCTL_HAL_GET_CACHE_INFO,  0, OALIoCtlHalGetCacheInfo },
    { IOCTL_HAL_POSTINIT,        0, PostInit },
    { IOCTL_HAL_INITREGISTRY,    0, InitRegistry },
    { IOCTL_HAL_INIT_RTC,        0, OALIoCtlHalInitRTC },
    { N72_IOCTL_CLAIM_LCD,       0, ClaimLcd },
    { 0,                        0, NULL }
};

static BOOL InitInterrupts(void)
{
    DWORD bank, slot;

    vic[0] = OALPAtoVA(N72_VIC0_PA, FALSE);
    vic[1] = OALPAtoVA(N72_VIC1_PA, FALSE);
    for (bank = 0; bank < VIC_BANKS; ++bank) {
        DWORD id;

        if (vic[bank] == NULL)
            return FALSE;
        id = (VIC_REG(bank, VIC_PERIPH_ID0) & 0xFFu) |
             ((VIC_REG(bank, VIC_PERIPH_ID1) & 0x0Fu) << 8);
        if (id != PL192_ID) {
            N72Log("Unexpected VIC ID ");
            N72LogHex(id);
            N72Log("\r\n");
            return FALSE;
        }
    }

    OALIntrMapInit();
    for (bank = 0; bank < VIC_BANKS; ++bank) {
        VIC_REG(bank, VIC_DISABLE) = 0xFFFFFFFFu;
        VIC_REG(bank, VIC_SOFT_CLEAR) = 0xFFFFFFFFu;
        VIC_REG(bank, VIC_SELECT) = 0;             /* Route all sources to IRQ. */
    }
    N72DrainWrites();

    for (bank = 0; bank < VIC_BANKS; ++bank) {
        /* Clear inherited in-service priorities with all sources masked. */
        for (slot = 0; slot <= VIC_PRIORITY_LEVELS; ++slot) {
            (void)VIC_REG(bank, VIC_ACTIVE_VECTOR);
            VIC_REG(bank, VIC_ACTIVE_VECTOR) = 1;
        }
        VIC_REG(bank, VIC_PRIORITY_MASK) = 0xFFFFu;
        for (slot = 0; slot < VIC_BANK_SIZE; ++slot) {
            VIC_REG(bank, VIC_VECTOR_BASE + slot * sizeof(DWORD)) = bank * VIC_BANK_SIZE + slot;
            VIC_REG(bank, VIC_SLOT_PRIORITY + slot * sizeof(DWORD)) = VIC_PRIORITY_LEVELS - 1;
        }
    }
    N72DrainWrites();
    vicReady = TRUE;
    return TRUE;
}

static void SetIrq(DWORD irq, DWORD offset)
{
    VIC_REG(irq / VIC_BANK_SIZE, offset) = 1u << (irq % VIC_BANK_SIZE);
}

static BOOL SetDriverIrqs(UINT32 count, const UINT32 *irqs, DWORD offset)
{
    UINT32 i;

    if (!vicReady || (count != 0 && irqs == NULL))
        return FALSE;

    for (i = 0; i < count; ++i) {
        if (irqs[i] >= VIC_BANKS * VIC_BANK_SIZE || irqs[i] == N72_TIMER_IRQ)
            return FALSE;
    }
    for (i = 0; i < count; ++i)
        SetIrq(irqs[i], offset);
    N72DrainWrites();
    return TRUE;
}

BOOL OALIntrEnableIrqs(UINT32 count, const UINT32 *irqs)
{
    return SetDriverIrqs(count, irqs, VIC_ENABLE);
}

void OALIntrDisableIrqs(UINT32 count, const UINT32 *irqs)
{
    SetDriverIrqs(count, irqs, VIC_DISABLE);
}

void OALIntrDoneIrqs(UINT32 count, const UINT32 *irqs)
{
    SetDriverIrqs(count, irqs, VIC_ENABLE);
}

BOOL OALIntrRequestIrqs(DEVICE_LOCATION *device, UINT32 *count, UINT32 *irqs)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irqs);
    /* The kernel timer is onboard. Device drivers have no bindings yet. */
    if (count != NULL)
        *count = 0;
    return FALSE;
}

DWORD OEMInterruptHandler(DWORD returnAddress)
{
    DWORD bank, irq, pending = 0;
    DWORD timerStatus = 0;
    DWORD sysintr = SYSINTR_NOP;
    BOOL timerPending;

    UNREFERENCED_PARAMETER(returnAddress);
    if (!vicReady)
        return SYSINTR_NOP;

    for (bank = 0; bank < VIC_BANKS; ++bank) {
        pending = VIC_REG(bank, VIC_IRQ_STATUS);
        if (pending != 0)
            break;
    }
    if (bank == VIC_BANKS) {
        if (!irqReported) {
            irqReported = TRUE;
            N72Log("IRQ with no VIC pending\r\n");
        }
        return SYSINTR_NOP;
    }

    irq = VIC_REG(bank, VIC_ACTIVE_VECTOR);       /* Acknowledge the controller. */
    timerPending = bank == 0 && (pending & TIMER_IRQ_BIT) != 0 &&
                   (irq == N72_TIMER_IRQ || pending == TIMER_IRQ_BIT);
    if (timerPending) {
        timerStatus = N72AcknowledgeTimer();
    } else if (irq / VIC_BANK_SIZE == bank && (pending & (1u << (irq % VIC_BANK_SIZE)))) {
        SetIrq(irq, VIC_DISABLE);
        sysintr = NKCallIntChain((BYTE)irq);
        if (sysintr == SYSINTR_NOP) {
            SetIrq(irq, VIC_ENABLE);
        } else if (sysintr == SYSINTR_CHAIN || !NKIsSysIntrValid(sysintr)) {
            sysintr = OALIntrTranslateIrq(irq);
            /* Leave unclaimed sources masked until a driver enables them. */
            if (sysintr == (DWORD)SYSINTR_UNDEFINED)
                sysintr = SYSINTR_NOP;
        }
    }
    N72DrainWrites();
    VIC_REG(bank, VIC_ACTIVE_VECTOR) = 1;         /* End of interrupt. */
    N72DrainWrites();

    if (!irqReported) {
        irqReported = TRUE;
        N72Log("IRQ VIC");
        OEMWriteDebugByte((BYTE)('0' + bank));
        N72Log(" p=");
        N72LogHex(pending);
        N72Log(" v=");
        N72LogHex(irq);
        N72Log("\r\n");
        if (timerPending) {
            N72Log("Timer4 IRQ status ");
            N72LogHex(timerStatus);
            N72Log("\r\n");
        }
    }
    return timerPending ? N72TimerInterrupt(timerStatus) : sysintr;
}

void OEMInterruptHandlerFIQ(void)
{
    /* InitInterrupts routes every PL192 source to IRQ. */
}

__declspec(noreturn) static void HaltBoot(const char *reason)
{
    N72ClearBootSplash();
    N72Log(reason);
    N72DrainWrites();
    for (;;) {}  /* Preserve the error on the LCD with IRQs masked. */
}

void OEMInit(void)
{
    BOOL interruptsEnabled = INTERRUPTS_ENABLE(FALSE);
    DWORD timerStatus, raw, pending, enabled;

    NKForceCleanBoot();
    OEMInitDebugSerial();
    N72Log("OEMInit CPU ");
    N72LogHex(N72CpuId());
    N72Log("\r\n");
    OALCacheGlobalsInit();

    if (!InitInterrupts())
        HaltBoot("VIC initialization failed\r\n");
    N72Log("PL192 controllers initialized\r\n");

    if (!N72StartTimer())
        HaltBoot("Timer counter unavailable\r\n");
    timerStatus = N72WaitForTimerCompare();
    SetIrq(N72_TIMER_IRQ, VIC_ENABLE);
    N72DrainWrites();
    raw = VIC_REG(0, VIC_RAW_STATUS);
    pending = VIC_REG(0, VIC_IRQ_STATUS);
    enabled = VIC_REG(0, VIC_ENABLE);

    N72Log("Timer armed at 100 Hz\r\n");
    N72Log("Timer4 status ");
    N72LogHex(timerStatus);
    N72Log("\r\nVIC0 raw/irq ");
    N72LogHex(raw);
    N72Log(" ");
    N72LogHex(pending);
    N72Log("\r\nVIC0 enable ");
    N72LogHex(enabled);
    N72Log("\r\n");
    N72DrainWrites();
    INTERRUPTS_ENABLE(interruptsEnabled);
}
