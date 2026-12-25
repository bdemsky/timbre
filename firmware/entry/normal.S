/* SPDX-License-Identifier: GPL-3.0-only */
/* Nonreturning normal continuation only. See timbre.ld for placement.
 * Both views must map the same flash. */
#include "trace.inc"
.option push
.option norelax
.option norvc
.section .timbre.normal,"ax",@progbits
.balign 4
.globl spv5048_normal
spv5048_normal:
    mark 1
    sw zero,24(t3)
    sw zero,16(t3)
    sw zero,20(t3)
    bnez a0, app_denied
    csrci mstatus, 8
    csrw mie, zero
    /* First establish a direct, same-view destination while stackless. */
    lla t0, app_trap
    csrw mtvec, t0
    csrr t1, mtvec
    bne t0,t1,app_denied
    lui t0, %hi(canonical)
    jalr zero, %lo(canonical)(t0)
canonical:
    lla t0, app_trap
    csrw mtvec, t0
    csrr t1, mtvec
    bne t0,t1,app_denied
    /* The layout leaves the top 256 bytes with the ROM.
     * No gp relaxation, TLS, constructors or writable data initializers. */
    li sp, 0x13ff00
    li gp, 0x102800
    li t0, 0x6000
    csrs mstatus, t0
    csrr t1, mstatus
    and t1, t1, t0
    beqz t1,app_denied
    csrw fcsr, zero
    /* The runtime is linked at its execution address. Preserve the
     * separate 0x1000 clock island. Compare every word before use. */
    lla t0, runtime_load
    li t1, 0x2000
    lla t2, runtime_end
    li t3, 0xd600
    bltu t3,t2,app_denied
    bgeu t1,t2,app_denied
1:  lw t3,0(t0)
    sw t3,0(t1)
    addi t0,t0,4
    addi t1,t1,4
    bltu t1,t2,1b
    fence iorw,iorw
    lla t0, runtime_load
    li t1, 0x2000
2:  lw t3,0(t0)
    lw t4,0(t1)
    bne t3,t4,app_denied
    addi t0,t0,4
    addi t1,t1,4
    bltu t1,t2,2b
    fence.i
    /* Independent high-water mark, untouched by the clock island. */
    li t3,0x13ef98
    li t4,1
    sw t4,0(t3)
    li t3,0x20110000
    li t4,16
    sw t4,84(t3)
    li t4,528
    sw t4,128(t3)
    sw t4,132(t3)
    fence iorw,iorw
    call spv5048_application
    j app_denied
app_trap:
    capture 1
app_denied:
    indicate
.option pop

/* Link order local.o, cold.o, normal.o. Verified on closure.o. */
.section .timbre.local,"ax",@progbits
.globl spv_island_end
spv_island_end:

.section .timbre.load,"a",@progbits
.balign 4
.word 0x314d4c49
.globl runtime_load
runtime_load:
