/* Kaizen USB development boot, X-E2 4.11 (FM_EXR2.BIN).
 *
 * The SD card's first stage initializes internal flash with the boot ROM's
 * routines, loads Fujifilm's own loader from it, loads this file to 0x1d000000
 * and calls it. This program hooks one call in that loader and returns, so the
 * camera starts normally from internal flash. The hook runs once, right after
 * the main program is unpacked, and changes RAM only: the configuration reader
 * answers 1 for key 0xF7, which opens the USB debug protocol. The stored
 * configuration byte is not changed. Any unexpected word leaves stock as is.
 */
.syntax unified
.arch armv7-a
.arm

.equ LOADER_CALL, 0x1d84         /* bl 0x2278: unpack the main program */
.equ LOADER_CALL_WORD, 0xeb00013b
.equ UNPACK, 0x2278
.equ HOOK, 0x90000               /* loader-time free space (0x1000 bytes) */
.equ READER, 0x9446ac            /* configuration byte reader, key in r0 */
.equ READER_WORD, 0xe92d4818     /* push {r3, r4, fp, lr} */
.equ GATE, 0x390000              /* RAM stock leaves unused */

.macro maintain reg              /* clean+invalidate the line, then I-cache */
    mcr p15, 0, \reg, c7, c14, 1
    dsb
    mcr p15, 0, \reg, c7, c5, 1
    dsb
    isb
.endm

entry:                           /* stage-1 stack; preserves r4 and up */
    ldr r0, =LOADER_CALL
    ldr r1, [r0]
    ldr r2, =LOADER_CALL_WORD
    cmp r1, r2
    bxne lr
    adr r1, hook
    ldr r2, =HOOK
    adr r3, hook_end
1:  ldr ip, [r1], #4
    str ip, [r2], #4
    cmp r1, r3
    blo 1b
    ldr r2, =HOOK
    add r3, r2, #(hook_end - hook)
2:  maintain r2
    add r2, r2, #32
    cmp r2, r3
    blo 2b
    ldr r1, bl_hook
    str r1, [r0]
    bic r0, r0, #31
    maintain r0
    bx lr
bl_hook:
    .word 0xeb000000 | (((HOOK - LOADER_CALL - 8) >> 2) & 0xffffff)
.ltorg

.balign 32
hook:                            /* position independent; runs at HOOK */
    push {r4, lr}
    ldr r4, =UNPACK
    blx r4
    cmp r0, #0
    popne {r4, pc}               /* stock handles its own load failure */
    ldr r1, =READER
    ldr r2, [r1]
    ldr r3, =READER_WORD
    cmp r2, r3
    popne {r4, pc}
    adr r2, gate
    ldr r3, =GATE
    ldm r2, {r0, r2, r4, ip, lr}
    stm r3, {r0, r2, r4, ip, lr}
    maintain r3
    ldr r2, reader_branch
    str r2, [r1]
    bic r1, r1, #31
    maintain r1
    mov r0, #0
    pop {r4, pc}
reader_branch:
    .word 0xea000000 | (((GATE - READER - 8) >> 2) & 0xffffff)
gate:                            /* copied to GATE */
    cmp r0, #0xf7
    moveq r0, #1
    bxeq lr
    .word READER_WORD
    .word 0xea000000 | (((READER + 4 - GATE - 16 - 8) >> 2) & 0xffffff)
.ltorg
.balign 4
hook_end:
