.syntax unified
.arm
.section .text.start, "ax"
.global _start
.type _start, %function
_start:
    ldr sp, =__stack_top

    ldr r0, =__data_load
    ldr r1, =__data_start
    ldr r2, =__data_end
1:  cmp r1, r2
    ldrlo r3, [r0], #4
    strlo r3, [r1], #4
    blo 1b

    ldr r1, =__bss_start
    ldr r2, =__bss_end
    mov r3, #0
2:  cmp r1, r2
    strlo r3, [r1], #4
    blo 2b

    bl run
    udf #0
.size _start, .-_start
