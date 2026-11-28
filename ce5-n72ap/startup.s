        AREA    |.text|, CODE, READONLY, ALIGN=2
        IMPORT  KernelStart
        EXPORT  StartUp
        EXPORT  g_oalAddressTable[DATA]

; Enter in ARM supervisor mode with IRQ/FIQ masked and MMU and caches disabled.
; CE 5 ARMV4I builds legacy page descriptors and programs TTBR0 only.
StartUp
        msr     cpsr_c, #0xD3          ; Supervisor mode with IRQ and FIQ masked

        ; Leave a four-row marker in the LCD buffer before CE enables the MMU.
        ldr     r0, =0x0FC00000
        ldr     r1, =0x00FFC000
        mov     r2, #1280
MarkEntry
        str     r1, [r0], #4
        subs    r2, r2, #1
        bne     MarkEntry
        mcr     p15, 0, r2, c7, c10, 4  ; Drain framebuffer writes

        mrc     p15, 0, r1, c1, c0, 0
        bic     r1, r1, #0x00800000     ; SCTLR.XP
        bic     r1, r1, #0x01000000     ; SCTLR.VE: use CE's exception vectors
        mcr     p15, 0, r1, c1, c0, 0
        mov     r1, #0
        mcr     p15, 0, r1, c2, c0, 2   ; TTBCR.N = 0
        mcr     p15, 0, r1, c7, c5, 4   ; Synchronize the instruction stream
        adr     r0, g_oalAddressTable   ; Physical pointer with the MMU off
        b       KernelStart

; Cached VA, physical address, size in MiB.
; RAM window follows the OpeniBoot S5L8720 identity map. Validate it on the
; device before finalizing the BSP's image, RAM and framebuffer reservations.
g_oalAddressTable
        DCD     0x80000000, 0x08000000, 128
        DCD     0x90000000, 0x38E00000, 1  ; Both PL192 interrupt controllers
        DCD     0x90100000, 0x3C700000, 1  ; S5L8720 timers
        DCD     0x90200000, 0x3D100000, 1  ; Chip clock configuration
        DCD     0, 0, 0

        LTORG
        END
