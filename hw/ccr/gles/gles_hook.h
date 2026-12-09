/*
 * Guest-call HLE hooks for the CCR emulation (front-end #1 of the GLES2
 * host-offload interface, see hw/ccr/gles/gles_wire.h).  TEMP/experimental.
 */
#ifndef TARGET_ARM_GLES_HOOK_H
#define TARGET_ARM_GLES_HOOK_H

#ifndef CONFIG_USER_ONLY
#include "qemu/osdep.h"

/* Translate-time: is there a hook at this ARM-mode PC with this insn word? */
bool gles_hook_match(uint32_t pc, uint32_t insn);
#endif

#endif
