; Copyright 2026 The Venetium-W10M Authors. GPL-3.0 (see LICENSE).
;
; thunks_arm64.asm -- the vtable every tracing proxy (trace.cc) points at.
;
; Entry N loads N into x16 and joins vw_thunk_common, which
;   1. saves the caller's argument registers (x0-x7, d0-d7, x8),
;   2. calls vw_trace_call(proxy, N, regs): it logs the call, may rewrite the
;      saved arguments, and returns the real object to call,
;   3. calls slot N of the real object's vtable with the saved arguments and
;      a copy of the caller's first 64 bytes of stack arguments,
;   4. calls vw_trace_return(proxy, N, result, regs) and returns the result.
; COM methods return their result in x0 (an HRESULT, or a count for
; AddRef/Release), which is all this keeps.

#include "ksarm64.h"

        IMPORT  vw_trace_call
        IMPORT  vw_trace_return

        TEXTAREA

; Frame (fp = sp after the prolog):
;   fp+0x00  fp, lr
;   fp+0x10  x0..x7        (the regs block handed to the C side)
;   fp+0x50  d0..d7
;   fp+0x90  x8, slot
;   fp+0xa0  result, real object
;   fp+0xe0  the caller's stack arguments
        NESTED_ENTRY vw_thunk_common
        PROLOG_SAVE_REG_PAIR fp, lr, #-0xe0!
        stp     x0, x1, [fp, #0x10]
        stp     x2, x3, [fp, #0x20]
        stp     x4, x5, [fp, #0x30]
        stp     x6, x7, [fp, #0x40]
        stp     d0, d1, [fp, #0x50]
        stp     d2, d3, [fp, #0x60]
        stp     d4, d5, [fp, #0x70]
        stp     d6, d7, [fp, #0x80]
        stp     x8, x16, [fp, #0x90]

        mov     x1, x16
        add     x2, fp, #0x10
        bl      vw_trace_call
        str     x0, [fp, #0xa8]

        sub     sp, sp, #0x40
        ldp     x9, x10, [fp, #0xe0]
        stp     x9, x10, [sp, #0x00]
        ldp     x9, x10, [fp, #0xf0]
        stp     x9, x10, [sp, #0x10]
        ldp     x9, x10, [fp, #0x100]
        stp     x9, x10, [sp, #0x20]
        ldp     x9, x10, [fp, #0x110]
        stp     x9, x10, [sp, #0x30]

        ldp     d0, d1, [fp, #0x50]
        ldp     d2, d3, [fp, #0x60]
        ldp     d4, d5, [fp, #0x70]
        ldp     d6, d7, [fp, #0x80]
        ldp     x8, x16, [fp, #0x90]
        ldp     x2, x3, [fp, #0x20]
        ldp     x4, x5, [fp, #0x30]
        ldp     x6, x7, [fp, #0x40]
        ldr     x1, [fp, #0x18]
        ldr     x0, [fp, #0xa8]
        ldr     x17, [x0]
        ldr     x17, [x17, x16, lsl #3]
        blr     x17
        mov     sp, fp

        str     x0, [fp, #0xa0]
        ldr     x0, [fp, #0x10]
        ldr     x1, [fp, #0x98]
        ldr     x2, [fp, #0xa0]
        add     x3, fp, #0x10
        bl      vw_trace_return
        ldr     x0, [fp, #0xa0]

        EPILOG_RESTORE_REG_PAIR fp, lr, #0xe0!
        EPILOG_RETURN
        NESTED_END vw_thunk_common

        MACRO
        THUNK $N
        LEAF_ENTRY vw_thunk_$N
        mov     x16, #$N
        b       vw_thunk_common
        LEAF_END vw_thunk_$N
        MEND

        THUNK 0
        THUNK 1
        THUNK 2
        THUNK 3
        THUNK 4
        THUNK 5
        THUNK 6
        THUNK 7
        THUNK 8
        THUNK 9
        THUNK 10
        THUNK 11
        THUNK 12
        THUNK 13
        THUNK 14
        THUNK 15
        THUNK 16
        THUNK 17
        THUNK 18
        THUNK 19
        THUNK 20
        THUNK 21
        THUNK 22
        THUNK 23
        THUNK 24
        THUNK 25
        THUNK 26
        THUNK 27
        THUNK 28
        THUNK 29
        THUNK 30
        THUNK 31
        THUNK 32
        THUNK 33
        THUNK 34
        THUNK 35
        THUNK 36
        THUNK 37
        THUNK 38
        THUNK 39
        THUNK 40
        THUNK 41
        THUNK 42
        THUNK 43
        THUNK 44
        THUNK 45
        THUNK 46
        THUNK 47
        THUNK 48
        THUNK 49
        THUNK 50
        THUNK 51
        THUNK 52
        THUNK 53
        THUNK 54
        THUNK 55
        THUNK 56
        THUNK 57
        THUNK 58
        THUNK 59
        THUNK 60
        THUNK 61
        THUNK 62
        THUNK 63
        THUNK 64
        THUNK 65
        THUNK 66
        THUNK 67
        THUNK 68
        THUNK 69
        THUNK 70
        THUNK 71
        THUNK 72
        THUNK 73
        THUNK 74
        THUNK 75
        THUNK 76
        THUNK 77
        THUNK 78
        THUNK 79

        END
