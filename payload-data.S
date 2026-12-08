/* SPDX-License-Identifier: GPL-2.0-or-later */
	.section .rodata.falcon_dtb, "a"
	.balign 8
	.global falcon_handoff, falcon_handoff_end
falcon_handoff:
	.incbin "handoff.dtbo"
falcon_handoff_end:
