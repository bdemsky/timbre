/* SPDX-License-Identifier: GPL-3.0-only
 * Direct flash access, not part of recovery. No stack, XIP fetch or
 * function call between a ROM return and qualification of its context.
 * Preserve a0, the raw ROM result. t0 and t1 are caller-saved. */
.macro profile_return_guard stop
    csrr t0,mstatus
    andi t0,t0,8
    bnez t0,\stop
    csrr t0,mie
    bnez t0,\stop
    csrr t0,mtvec
    lla t1,\stop
    bne t0,t1,\stop
.endm
