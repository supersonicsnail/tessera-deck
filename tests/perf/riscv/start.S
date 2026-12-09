/* Bare-metal start for QEMU's RISC-V "virt" machine: stack, .bss, FPU on, then main(). */
    .section .text.start
    .globl _start
_start:
    .option push
    .option norelax
    la gp, __global_pointer$
    .option pop
    la sp, __stack_top
    li t0, 0x6000          /* mstatus.FS = dirty: the FPU is on */
    csrs mstatus, t0
    la t0, __bss_start
    la t1, __bss_end
1:  bgeu t0, t1, 2f
    sw zero, 0(t0)
    addi t0, t0, 4
    j 1b
2:  call __libc_init_array
    li a0, 0
    li a1, 0
    call main
    call exit
3:  j 3b
