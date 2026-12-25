/* SPDX-License-Identifier: GPL-3.0-only */
/* Erase or program one fixed part of a settings sector.
 * No general flash API.
 * a0 bank, a1 operation step, a2 SRAM page, a3 raw tuple. The meaning of the
 * tuple is unknown, so it decides nothing. Only a complete readback does.
 * Only the journal owner may invoke this while quiescent and masked. */
#include "profile-guard.inc"
.section .timbre.local,"ax",@progbits
.option push
.option norvc
.option norelax
.balign 4
.globl spv_profile_mutate
.hidden spv_profile_mutate
.type spv_profile_mutate,@function
spv_profile_mutate:
    li t0,2
    bgeu a0,t0,.Lrefuse
    li t0,4
    bgeu a1,t0,.Lrefuse
    or t0,a2,a3
    or t0,t0,sp
    andi t0,t0,15
    bnez t0,.Lrefuse
    li t0,0x102000
    bltu a2,t0,.Lrefuse
    bltu a3,t0,.Lrefuse
    li t0,0x13ee80
    bltu t0,a2,.Lrefuse
    bltu t0,a3,.Lrefuse
    /* Disjoint page and result. */
    addi t0,a2,256
    bgeu a3,t0,1f
    addi t0,a3,12
    bltu a2,t0,.Lrefuse
1:  li t0,0x13f400
    bltu sp,t0,.Lrefuse
    li t0,0x13ff00
    bltu t0,sp,.Lrefuse
    csrr t0,mie
    bnez t0,.Lrefuse
    csrr t0,mstatus
    andi t0,t0,8
    bnez t0,.Lrefuse
    li t1,0x20090000
    lw t0,0(t1)
    lw t2,0(t1)
    bne t0,t2,.Lrefuse
    li t2,0x1000000
    and t3,t0,t2
    bnez t3,.Lrefuse
    addi sp,sp,-32
    sw ra,28(sp)
    sw s0,24(sp)
    sw s1,20(sp)
    sw s2,16(sp)
    sw s3,12(sp)
    sw s6,0(sp)
    li s0,0x36000
    beqz a0,2f
    li s0,0x37000
2:  mv s1,a1
    mv s2,a2
    mv s3,a3
    csrr s6,mtvec
    lla t3,spv_profile_local_stop
    csrw mtvec,t3
    csrr t4,mtvec
    bne t3,t4,spv_profile_local_stop
    or t0,t0,t2
    sw t0,0(t1)
    fence iorw,iorw
    lw t3,0(t1)
    bne t3,t0,spv_profile_local_stop
    li t0,65536
3:  lw t3,8(t1)
    andi t3,t3,32
    bnez t3,4f
    addi t0,t0,-1
    bnez t0,3b
    j spv_profile_local_stop
4:  li t0,0x20002000
    li t1,0x33
    sw t1,32(t0)
    fence iorw,iorw
    lw t1,0(t0)
    lw t2,0(t0)
    bne t1,t2,spv_profile_local_stop
    ori t1,t1,128
    sw t1,0(t0)
    fence iorw,iorw
    lw t2,0(t0)
    bne t1,t2,spv_profile_local_stop
    li t0,100
5:  nop
    addi t0,t0,-1
    bnez t0,5b
    li a0,0
    li t0,0x82356
    jalr ra,t0,0
    profile_return_guard spv_profile_local_stop
    sw a0,0(s3)
    mv a0,s0
    bnez s1,.Lprogram
    li a1,488
    li t0,0x8213c
    j .Lcall
.Lprogram:
    mv a1,s2
    li t0,0x82200
    li a2,256
    li t1,1
    beq s1,t1,.Lcall
    li a2,228
    addi a0,s0,256
    li t1,2
    beq s1,t1,.Lcall
    li a2,4
    addi a0,s0,484
.Lcall:
    jalr ra,t0,0
    profile_return_guard spv_profile_local_stop
    sw a0,4(s3)
    li a0,0
    li t0,0x8236e
    jalr ra,t0,0
    profile_return_guard spv_profile_local_stop
    sw a0,8(s3)
    fence iorw,iorw
    li t1,0x20090000
    lw t0,0(t1)
    lw t2,0(t1)
    bne t0,t2,spv_profile_local_stop
    li t2,0x1000000
    and t3,t0,t2
    beqz t3,spv_profile_local_stop
    xor t0,t0,t2
    sw t0,0(t1)
    fence iorw,iorw
    fence.i
    lw t2,0(t1)
    bne t2,t0,spv_profile_local_stop
    /* Local witnesses, not proof of coherent flash mapping. */
    li t0,0x48000000
    lw t1,4(t0)
    li t2,0x40565053
    bne t1,t2,spv_profile_local_stop
    lw t1,36(t0)
    bne t1,t0,spv_profile_local_stop
    csrr t0,mie
    bnez t0,spv_profile_local_stop
    csrr t0,mstatus
    andi t0,t0,8
    bnez t0,spv_profile_local_stop
    csrw mtvec,s6
    csrr t0,mtvec
    bne t0,s6,spv_profile_local_stop
    li a0,1
    lw s6,0(sp)
    lw s3,12(sp)
    lw s2,16(sp)
    lw s1,20(sp)
    lw s0,24(sp)
    lw ra,28(sp)
    addi sp,sp,32
    ret
.Lrefuse:
    li a0,0
    ret
.globl spv_profile_local_stop
.hidden spv_profile_local_stop
spv_profile_local_stop:
    j spv_profile_local_stop
.size spv_profile_mutate,.-spv_profile_mutate
.option pop
