/* SPDX-License-Identifier: GPL-3.0-only */
/* Dedicated diagnostic image only. Volatile record below the application
 * stack. All instructions expand in place, even in the copied island. */
.macro mark code
    li t3,0x13ef80
    li t4,\code
    sw t4,0(t3)
.endm
.macro capture kind
    li t3,0x13ef80
    csrr t4,mcause
    sw t4,4(t3)
    csrr t4,mepc
    sw t4,8(t3)
    csrr t4,mtval
    sw t4,12(t3)
    li t4,\kind
    sw t4,16(t3)
.endm
.macro delay count
    li t5,\count
91: addi t5,t5,-1
    bnez t5,91b
.endm
/* Only after termination. No stack, timer, literal pool or callbacks.
 * White preamble for a trap. Pulse group encodes the saved checkpoint. */
.macro indicate
    li t3,0x13ef80
    li s3,0
    lw s1,24(t3)
    li t4,11
    bne s1,t4,96f
    lw t4,16(t3)
    bnez t4,95f /* trap, retain the checkpoint */
    lw s1,28(t3)
    srli s3,s1,8
    andi s1,s1,255
    addi s1,s1,24 /* four pulses with the terminal path */
96: bnez s1,95f
    li s1,17 /* three pulses if the ILM copy never completed */
95:
    lw s2,16(t3)
    li t3,0x20110000
    mv s4,s1
    li s5,0
92: li t4,0x210
    sw t4,84(t3)
    sw t4,128(t3)
    sw t4,132(t3)
    delay 60000000
    beqz s2,93f
    li t4,16
    sw t4,84(t3)
    sw t4,128(t3)
    sw t4,132(t3)
    delay 40000000
    li t4,0x210
    sw t4,84(t3)
    sw t4,128(t3)
    sw t4,132(t3)
    delay 20000000
93: srli t6,s1,3
94: andi t4,s1,1
    slli t4,t4,9
    xori t4,t4,0x210
    sw t4,84(t3)
    andi t4,s1,2
    slli t4,t4,8
    xori t4,t4,0x210
    sw t4,128(t3)
    andi t4,s1,4
    slli t4,t4,7
    xori t4,t4,0x210
    sw t4,132(t3)
    delay 18000000
    li t4,0x210
    sw t4,84(t3)
    sw t4,128(t3)
    sw t4,132(t3)
    delay 12000000
    addi t6,t6,-1
    bgez t6,94b
    beqz s3,92b
    bnez s5,97f
    mv s1,s3
    li s5,1
    delay 42000000
    j 93b
97: mv s1,s4
    li s5,0
    delay 60000000
    j 92b
.endm
