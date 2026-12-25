/* SPDX-License-Identifier: GPL-3.0-only */
/* First code to run after reset. A held button, or a failed start, returns
 * to the ROM downloader. Do not change without testing on hardware. */
.option push
.option norvc
.option norelax
.section .timbre.first,"ax",@progbits
.balign 4
.globl timbre_first
timbre_first:
    jal zero, timbre_mask
.section .timbre.secondary,"ax",@progbits
.balign 4
.globl timbre_secondary
timbre_secondary:
    jal zero, timbre_mask

/* Byte offsets from the page bases loaded below. */
#define PAD_A    0x020
#define PAD_B    0x088
#define LOW_BANK 0x110
#define HIGH_BANK 0x114
#define RESET    0x024
#define LATCH    0x01c

.section .timbre.rescue,"ax",@progbits
.balign 4
.globl timbre_mask
timbre_mask:
    csrci mstatus, 8
    csrw mie, zero
    csrr s0, mcycle
    lui s1, 0x20110
    lw s3, PAD_A(s1)
    lw s4, PAD_B(s1)
    /* Compare whole pairs before the first write. One bad observation
     * in either of the first two pairs can require four pairs total. */
    li a5, 3
confirm_pads:
    fence iorw, iorw
    lw t1, PAD_A(s1)
    lw t4, PAD_B(s1)
    bne s3, t1, unstable_pads
    bne s4, t4, unstable_pads
    fence iorw, iorw
    li t0, 224
    sw t0, PAD_A(s1)
    fence iorw, iorw
    sw t0, PAD_B(s1)
    fence iorw, iorw
    /* Three ordered observations at most, never replay pad writes. */
    li a5, 3
pad_echo:
    fence iorw, iorw
    lw t1, PAD_A(s1)
    lw t4, PAD_B(s1)
    bne t1, t0, retry_pad
    beq t4, t0, prepared
retry_pad:
    addi a5, a5, -1
    bnez a5, pad_echo
    jal zero, abort_pads
prepared:
    /* Entry-relative low-word elapsed cycles. A bounded countdown also
     * catches a stopped CSR while instruction fetch still progresses. */
    li s5, 14400000
    li s6, 36000000
    li s7, 7200000
    li s8, 600000
    li s9, 0
    li s10, 0
    li a1, 0                /* first solo press, -1 disarmed */
    li a2, 0                /* release start */
    li a3, 0                /* observed hold qualified */
    li a7, 0                /* chord completion only */
    li a4, 1                /* one fresh window for bad final timing/data */
    li a6, 144000000        /* absolute solo deadline */
    li t2, 16000000
poll:
    csrr t0, mcycle
    sub t0, t0, s0
    addi t2, t2, -1
    beqz t2, abort_pads
    bltu t0, s5, poll
    sub t1, t0, s5
    li t3, 240000
    /* No synthetic catch-up. Reject gross oversleep. One bounded
     * re-observation window is available for transient deadline loss. */
    add t5, s6, t3
    bltu t0, t5, on_time
    sub t5, t0, s6
    bltu s7, t5, abort_pads
    jal zero, fresh
on_time:
    bltu t1, t3, sample
    beqz a7, missed
fresh:
    beqz a4, abort_pads
    li a4, 0
    li a7, 0
    add s6, t0, s7
missed:
    li s9, 0
    mv s5, t0
    li a1, -1
sample:
    fence iorw, iorw
    lw t1, LOW_BANK(s1)
    fence iorw, iorw
    lw t4, HIGH_BANK(s1)
    /* Reject a pair that consumed an entire scheduling interval.
     * This bounds observed counter span only, not hardware freshness. */
    fence iorw, iorw
    csrr t5, mcycle
    sub t5, t5, s0
    sub t5, t5, t0
    li s10, 0
    bgeu t5, t3, broken
    or t5, t1, t4
    beqz t5, broken
    li s10, 1
    andi t5, t1, 256
    andi t6, t4, 4
    or t5, t5, t6
    beqz t5, chord

    /* Only the measured complete idle/Down pair can select solo.
     * A release cannot outrank a chord on the same observation. */
    li s9, 0
    blt a1, zero, advance
    bltu a6, t0, cancel_down
    li t6, 0x20100
    bne t1, t6, cancel_down
    beqz t4, down
    li t6, 4
    bne t4, t6, cancel_down
    beqz a3, cancel_down
    bnez a2, debounce
    mv a2, t0
debounce:
    sub t5, t0, a2
    li t6, 2400000
    bgeu t5, t6, rescue
    jal zero, solo_active
down:
    li a2, 0
    bnez a1, continuing
    mv a1, t0
continuing:
    sub t5, t0, a1
    bltu t5, s7, advance
    li a3, 1
solo_active:
    bltu t0, s6, advance
    mv s6, a6
    jal zero, advance
broken:
    li s9, 0
    bnez a7, retry_input
    bltu t0, s6, cancel_down
retry_input:
    beqz a4, cancel_down
    li a4, 0
    li a7, 0
    add s6, t0, s7
    add s6, s6, t3
cancel_down:
    li a1, -1
    jal zero, advance
chord:
    li a1, -1
    beqz s9, restart
    sub t1, t0, s11
    bltu s8, t1, restart
    sub t1, t0, s9
    bgeu t1, s7, rescue
    jal zero, remember
restart:
    mv s9, t0
remember:
    mv s11, t0
advance:
    /* s6 closes admission. A chord in progress gets a completion
     * tail only. Never move the admission deadline on a new press. */
    beqz a7, admission
    beqz s9, timeout
    jal zero, schedule
admission:
    bltu t0, s6, schedule
    beqz s9, timeout
    add s6, s9, s7
    li a7, 1
schedule:
    add s5, s5, t3
    bltu s5, s6, wait_slot
    mv s5, s6
wait_slot:
    li t2, 300000
    jal zero, poll
timeout:
    li a0, 0
    jal zero, restore
rescue:
    li a0, 1
restore:
    sw s4, PAD_B(s1)
    fence iorw, iorw
    sw s3, PAD_A(s1)
    fence iorw, iorw
    /* Do not insert a restoration-read dependency after a chord. */
    bnez a0, domain
    beqz s10, terminal
    li a5, 3
restore_echo:
    fence iorw, iorw
    lw t0, PAD_B(s1)
    lw t1, PAD_A(s1)
    bne t0, s4, retry_restore
    beq t1, s3, domain
retry_restore:
    addi a5, a5, -1
    bnez a5, restore_echo
    jal zero, terminal

domain:
    /* A clear pre-state is mandatory even on normal handoff.
     * Avoid writing already-set bits. Retry visibility only. */
    lui t3, 0x8000
.macro enable page
    fence iorw, iorw
    lui s1, \page
    lw t0, 0(s1)
    /* A store copies every bit, so require consecutive full agreement.
     * Skipping a store needs only consecutive indications of enable. */
    li a5, 3
3:
    fence iorw, iorw
    lw t1, 0(s1)
    and t4, t0, t1
    and t4, t4, t3
    bnez t4, 2f
    beq t0, t1, 4f
    mv t0, t1
    addi a5, a5, -1
    bnez a5, 3b
    jal zero, terminal
4:
    or t0, t0, t3
    fence iorw, iorw
    sw t0, 0(s1)
    li a5, 3
1:
    fence iorw, iorw
    lw t1, 0(s1)
    and t1, t1, t3
    bnez t1, 2f
    addi a5, a5, -1
    bnez a5, 1b
    jal zero, terminal
2:
.endm
gate_clock:
    enable 0x20002
gate_release:
    enable 0x20003
    fence iorw, iorw
prestate:
    lui s2, 0x21008
    lw t0, LATCH(s2)
    blt t0, zero, terminal
    /* A set bit always vetoes. Two matching clear words also protect
     * the neighbors copied into the recovery request. */
    li a5, 3
confirm_clear:
    fence iorw, iorw
    lw t1, LATCH(s2)
    blt t1, zero, terminal
    bne t0, t1, unstable_clear
clear_agreed:
    beqz a0, timbre_after
request:
    lui t3, 0x80000
    or t0, t0, t3
    fence iorw, iorw
    sw t0, LATCH(s2)
    li a5, 3
request_echo:
    fence iorw, iorw
    lw t1, LATCH(s2)
    beq t1, t0, verified
    /* Only the unchanged pre-write word permits another observation. */
    or t1, t1, t3
    bne t1, t0, terminal
    addi a5, a5, -1
    bnez a5, request_echo
    jal zero, terminal
verified:
    fence iorw, iorw
reset:
    lw t0, RESET(s1)
    andi t1, t0, 2
    bnez t1, terminal
    /* Any set request vetoes reset. No guessed mask for status fields. */
    li a5, 3
confirm_reset:
    fence iorw, iorw
    lw t1, RESET(s1)
    andi t4, t1, 2
    bnez t4, terminal
    beq t0, t1, reset_agreed
    mv t0, t1
    addi a5, a5, -1
    bnez a5, confirm_reset
    jal zero, terminal
reset_agreed:
    ori t0, t0, 2
    fence iorw, iorw
    sw t0, RESET(s1)
    fence iorw, iorw
    jal zero, terminal
unstable_pads:
    /* No pad store yet. Exhaustion must skip restoration too. */
    mv s3, t1
    mv s4, t4
    addi a5, a5, -1
    bnez a5, confirm_pads
    jal zero, terminal
unstable_clear:
    mv t0, t1
    addi a5, a5, -1
    bnez a5, confirm_clear
    jal zero, terminal
abort_pads:
    fence iorw, iorw
    /* Fail before the decision without a path back to the selector. */
    sw s4, PAD_B(s1)
    fence iorw, iorw
    sw s3, PAD_A(s1)
    fence iorw, iorw
terminal:
    jal zero, terminal

/* Same-view, non-returning assembly handoff. No C ABI established. */
.section .timbre.after,"ax",@progbits
.balign 4
.globl timbre_after
timbre_after:
    fence iorw, iorw
    jal zero, spv5048_normal
.option pop
