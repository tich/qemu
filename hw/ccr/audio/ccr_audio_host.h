/*
 * ccr-audio host side: guest PCM streams -> QEMU audio voices. QEMU-internal
 * (not shared with the guest; the ABI is ccr_audio_dev.h).
 */
#ifndef HW_CCR_AUDIO_HOST_H
#define HW_CCR_AUDIO_HOST_H

#include "qemu/audio.h"
#include "ccr_audio_dev.h"

/*
 * Execute one command. *be is the device's audio backend (resolved lazily on
 * the first OPEN, so a VM that never plays audio never touches the host's
 * audio system). Returns a CCR_AUDIO_ST_* status, *ret the command's result.
 */
uint32_t ccr_audio_host_exec(AudioBackend **be, const CcrAudioCmd *cmd,
                             const uint8_t *data, uint32_t *ret);

#endif
