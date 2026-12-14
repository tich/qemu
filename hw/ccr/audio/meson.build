# ccr-audio: HLE guest PCM output (ccr_audio_dev.c MMIO shell, ccr_audio_host.c ->
# QEMU audio voices). See README.md / ccr_audio_dev.h.
system_ss.add(when: 'CONFIG_CCR', if_true: files('ccr_audio_dev.c', 'ccr_audio_host.c'))
