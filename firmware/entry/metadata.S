/* SPDX-License-Identifier: GPL-3.0-only */
/* Image header. No code, no device-unique fields or writable tail. */
.section .timbre.metadata,"a",@progbits
.ascii "SPV@"
.word timbre_secondary, 0x4f414d41, 0xc000
.word timbre_date, timbre_time, 4
.asciz "CPU"
.word timbre_first, timbre_length, timbre_sum
.macro record name
.asciz "\name"
.word 0x48038000, 0, 0
.endm
record MOD
record PBK
record EXT

.section .timbre.stamp,"a",@progbits
.balign 4
.global timbre_date, timbre_time
timbre_date:
.asciz __DATE__
timbre_time:
.asciz __TIME__
