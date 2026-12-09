/* SPDX-License-Identifier: GPL-3.0-only
 * Stand-in for Rockbox's config.h, for arm.S. S5L8702: ARM926EJ-S (ARMv5TE).
 * No USE_IRAM: Apple owns the IRAM, so every routine goes to .text. */
#define ARM_ARCH 5
#define CPU_ARM 1
#define CPU_ARM_CLASSIC 1

#ifdef __ASSEMBLER__
/* From Rockbox firmware/export/config.h. On ARMv5 a load into pc switches
 * to Thumb as needed, so the plain form returns to Thumb callers too. */
.macro ldmpc cond="", order="ia", regs
    ldm\order\cond sp!, { \regs, pc }
.endm
.macro ldrpc cond=""
    ldr\cond pc, [sp], #4
.endm
#endif
