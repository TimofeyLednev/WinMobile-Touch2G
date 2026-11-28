        AREA    |.text|, CODE, READONLY, ALIGN=2
        IMPORT  DataAbortHandler
        IMPORT  ExceptionVectors
        EXPORT  OEMDataAbortHandler
        EXPORT  OEMARMCacheMode
        EXPORT  OEMCacheRangeFlush
        EXPORT  N72RemoveBootIdentity
        EXPORT  N72CpuId
        EXPORT  N72DrainWrites

OEMDataAbortHandler
        b       DataAbortHandler

OEMARMCacheMode
        mrc     p15, 0, r1, c1, c0, 0
        tst     r1, #1
        bne     CacheFlags

        ; KernelStart has cleared its first-level table. The ARM1176
        ; translates the instruction after it turns on the MMU, while
        ; that instruction still runs at a physical address.
        ldr     r1, =ExceptionVectors
        sub     r1, r1, #0x80000000
        add     r1, r1, #0x08000000
        sub     r1, r1, #0x4000         ; ExceptionVectors follows the L1 table
        adr     r2, OEMARMCacheMode
        mov     r2, r2, lsr #20
        mov     r3, r2, lsl #20
        orr     r3, r3, #0x400          ; Privileged read/write section
        orr     r3, r3, #2
        str     r3, [r1, r2, lsl #2]
        mov     r3, #0
        mcr     p15, 0, r3, c7, c10, 4
CacheFlags
        mov     r0, #0x0C               ; Cacheable, write-back RAM
        bx      lr

N72RemoveBootIdentity
        mrc     p15, 0, r1, c1, c0, 0
        tst     r1, #1
        bxeq    lr
        ldr     r1, =ExceptionVectors
        sub     r1, r1, #0x4000
        orr     r1, r1, #0x20000000     ; Write through CE's uncached alias
        ldr     r2, =OEMARMCacheMode
        sub     r2, r2, #0x80000000
        add     r2, r2, #0x08000000
        mov     r2, r2, lsr #20
        mov     r0, #0
        str     r0, [r1, r2, lsl #2]
        mcr     p15, 0, r0, c7, c10, 4
        mcr     p15, 0, r0, c8, c7, 0
        mcr     p15, 0, r0, c7, c5, 4
        bx      lr

N72CpuId
        mrc     p15, 0, r0, c0, c0, 0
        bx      lr

N72DrainWrites
        mov     r0, #0
        mcr     p15, 0, r0, c7, c10, 4
        bx      lr

; void OEMCacheRangeFlush(void *address, DWORD length, DWORD flags)
; CE requests a whole-cache operation with both address and length zero.
OEMCacheRangeFlush
        cmp     r1, #0
        bne     BeginFlush
        cmp     r0, #0
        bicne   r2, r2, #7              ; An empty range takes no cache action
BeginFlush
        tst     r2, #5                  ; Data clean or clean/invalidate
        beq     InstructionCache
        cmp     r1, #0
        bne     DataRange
        b       AllData

DataRange
        adds    r12, r0, r1
        bcs     AllData
        bic     r3, r0, #31             ; ARM1176 has 32-byte cache lines
        and     r0, r0, #31
        adds    r1, r1, r0
        bcs     AllData
        cmp     r1, #0x8000
        bhs     AllData
DataLine
        tst     r2, #1
        mcrne   p15, 0, r3, c7, c14, 1
        mcreq   p15, 0, r3, c7, c10, 1
        add     r3, r3, #32
        subs    r1, r1, #32
        bhi     DataLine
        b       InstructionCache

AllData
        mov     r3, #0
        tst     r2, #1
        mcrne   p15, 0, r3, c7, c14, 0
        mcreq   p15, 0, r3, c7, c10, 0

InstructionCache
        mov     r3, #0
        mcr     p15, 0, r3, c7, c10, 4
        tst     r2, #2
        mcrne   p15, 0, r3, c7, c5, 0    ; Invalidate I-cache
        mcrne   p15, 0, r3, c7, c5, 6    ; Invalidate branch predictor
        tst     r2, #0x18
        mcrne   p15, 0, r3, c8, c7, 0    ; Invalidate the unified TLB
        mcr     p15, 0, r3, c7, c10, 4
        mcr     p15, 0, r3, c7, c5, 4
        bx      lr

        LTORG
        END
