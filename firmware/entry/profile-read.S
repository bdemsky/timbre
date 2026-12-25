/* SPDX-License-Identifier: GPL-3.0-only */
/* Read one page of a settings sector. Caller has exclusive ownership. a0 = aligned flash offset, a1 = SRAM page,
 * a2 = three raw ROM results. No flash-backed instructions or constants. */
#include "profile-guard.inc"
.section .timbre.local,"ax",@progbits
.option push
.option norelax
.option norvc
.balign 4
.globl spv_profile_read
.type spv_profile_read,@function
spv_profile_read:
    li t0,0x36000
    sub t0,a0,t0
    li t1,8192
    bgeu t0,t1,.Lreject
    andi t0,a0,255
    bnez t0,.Lreject
    or t0,a1,a2
    andi t0,t0,15
    bnez t0,.Lreject
    li t0,0x102000
    bltu a1,t0,.Lreject
    bltu a2,t0,.Lreject
    li t0,0x13ee80
    bltu t0,a1,.Lreject
    bltu t0,a2,.Lreject
    /* Keep the 12-byte status tuple out of the ROM destination. */
    addi t0,a1,256
    bgeu a2,t0,4f
    addi t0,a2,12
    bltu a1,t0,.Lreject
4:  andi t0,sp,15
    bnez t0,.Lreject
    li t0,0x13f400
    bltu sp,t0,.Lreject
    li t0,0x13ff00
    bltu t0,sp,.Lreject
    csrr t0,mie
    bnez t0,.Lreject
    csrr t0,mstatus
    andi t0,t0,8
    bnez t0,.Lreject
    li t1,0x20090000
    lw t0,0(t1)
    li t2,0x1000000
    and t3,t0,t2
    bnez t3,.Lreject
    lw t3,0(t1)
    bne t3,t0,.Lreject
    addi sp,sp,-32
    sw ra,28(sp)
    sw s0,24(sp)
    sw s1,20(sp)
    sw s2,16(sp)
    sw s3,12(sp)
    mv s0,a0
    mv s1,a1
    mv s2,a2
    csrr s3,mtvec
    lla t3,spv_profile_trap
    csrw mtvec,t3
    csrr t4,mtvec
    bne t3,t4,spv_profile_trap
    or t0,t0,t2
    sw t0,0(t1)
    fence iorw,iorw
    lw t3,0(t1)
    bne t3,t0,spv_profile_trap
    li t3,65536
1:  lw t0,8(t1)
    andi t0,t0,32
    bnez t0,2f
    addi t3,t3,-1
    bnez t3,1b
    j spv_profile_trap
2:  li t1,0x20002000
    li t0,0x33
    sw t0,32(t1)
    fence iorw,iorw
    lw t0,0(t1)
    lw t2,0(t1)
    bne t0,t2,spv_profile_trap
    ori t0,t0,128
    sw t0,0(t1)
    fence iorw,iorw
    lw t2,0(t1)
    bne t2,t0,spv_profile_trap
    li t0,100
3:  nop
    addi t0,t0,-1
    bnez t0,3b
    li a0,0
    li t0,0x82356
    jalr ra,t0,0
    profile_return_guard spv_profile_trap
    sw a0,0(s2)
    mv a0,s0
    mv a1,s1
    li a2,256
    li t0,0x8225e
    jalr ra,t0,0
    profile_return_guard spv_profile_trap
    sw a0,4(s2)
    li a0,0
    li t0,0x8236e
    jalr ra,t0,0
    profile_return_guard spv_profile_trap
    sw a0,8(s2)
    fence iorw,iorw
    li t1,0x20090000
    lw t0,0(t1)
    lw t2,0(t1)
    bne t0,t2,spv_profile_trap
    li t2,0x1000000
    and t3,t0,t2
    beqz t3,spv_profile_trap
    xor t0,t0,t2
    sw t0,0(t1)
    fence iorw,iorw
    fence.i
    lw t2,0(t1)
    bne t0,t2,spv_profile_trap
    /* Local witnesses only. A bus hang has no software timeout. */
    li t0,0x48000000
    lw t1,4(t0)
    li t2,0x40565053
    bne t1,t2,spv_profile_trap
    lw t1,36(t0)
    bne t1,t0,spv_profile_trap
    csrr t0,mie
    bnez t0,spv_profile_trap
    csrr t0,mstatus
    andi t0,t0,8
    bnez t0,spv_profile_trap
    csrw mtvec,s3
    csrr t0,mtvec
    bne t0,s3,spv_profile_trap
    lw s3,12(sp)
    lw s2,16(sp)
    lw s1,20(sp)
    lw s0,24(sp)
    lw ra,28(sp)
    addi sp,sp,32
    li a0,1
    ret
.Lreject:
    li a0,0
    ret
.balign 4
.globl spv_profile_trap
spv_profile_trap:
    j spv_profile_trap
.globl spv_profile_end
spv_profile_end:
.size spv_profile_read,.-spv_profile_read
.option pop
