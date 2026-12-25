/* SPDX-License-Identifier: GPL-3.0-only */
/* Only after normal.S, with IRQ masked and explicit ILM ownership.
 * Copy the single contiguous, PC-relative island to ILM + 4096. */
#include "trace.inc"
.option push
.option norelax
.option norvc
.text
.globl spv_switch_local
spv_switch_local:
    mv t6,ra
    mv t5,sp
    andi t0,sp,15
    bnez t0, denied
    li t0,0x13f800
    bltu sp,t0,denied
    li t0,0x13ff00
    bltu t0,sp,denied
    lla t0,spv_island
    lla t1,spv_island_end
    li t2,0x48002000
    bltu t0,t2,denied
    li t2,0x48036000
    bltu t2,t1,denied
    sub t3,t1,t0
    li t2,4096
    bltu t2,t3,denied
    bgeu t0,t1,denied
1:  lbu t3,0(t0)
    sb t3,0(t2)
    fence iorw,iorw
    lbu t4,0(t2)
    bne t3,t4,denied
    addi t0,t0,1
    addi t2,t2,1
    bltu t0,t1,1b
    mark 2
    lla t0,spv_switch_local
    sw t0,64(t3)
    lw t1,0(t0)
    sw t1,68(t3)
    lla t0,spv_island
    sw t0,72(t3)
    lw t1,0(t0)
    sw t1,76(t3)
    fence.i
    li t0,4096
    jr t0
denied:
    li a0,0
    ret

.section .timbre.local,"ax",@progbits
.balign 4
.globl spv_island
spv_island:
    mark 3
    csrr t0,mtvec
    lla t1,local_trap
    csrw mtvec,t1
    csrr t2,mtvec
    bne t1,t2,local_denied
    mark 4
    addi sp,sp,-48
    sw t0,32(sp)
    sw t6,36(sp)
    sw t5,40(sp)
    sw zero,0(sp)
    lla t0,local_read
    sw t0,4(sp)
    lla t0,local_write
    sw t0,8(sp)
    lla t0,local_sync
    sw t0,12(sp)
    li t0,0x01010101
    sw t0,16(sp)
    li t0,0x101
    sw t0,20(sp)
    lla t0,local_cycles
    sw t0,24(sp)
    mv a0,sp
    addi a1,sp,16
    call spv_cold_program
    li t0,5
    bne a0,t0,local_denied
    fence.i
    /* Necessary XIP data probe, no proof of sustained fetch. */
    li t0,0x48000000
    lw t1,4(t0)
    li t2,0x40565053
    bne t1,t2,local_denied
    lw t1,12(t0)
    li t2,0x4f414d41
    bne t1,t2,local_denied
    mark 13
    lw t0,64(t3)
    lw t1,68(t3)
    lw t2,0(t0)
    bne t1,t2,local_denied
    lw t0,72(t3)
    lw t1,76(t3)
    lw t2,0(t0)
    bne t1,t2,local_denied
    mark 14
    lw t0,32(sp)
    lw ra,36(sp)
    lw t1,40(sp)
    addi sp,sp,48
    bne sp,t1,local_denied
    csrw mtvec,t0
    csrr t1,mtvec
    bne t1,t0,local_denied
    li a0,1
    ret
local_read:
    fence iorw,iorw
    lw t0,0(a1)
    sw t0,0(a3)
    j local_sync
local_write:
    sw a3,0(a1)
local_sync:
    fence iorw,iorw
    li a0,1
    ret
local_cycles:
    rdcycle a0
    ret
local_trap:
    capture 2
local_denied:
    indicate
.option pop
