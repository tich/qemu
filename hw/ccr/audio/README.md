# ccr-audio: high-level-emulated guest audio output

Paravirtual MMIO device that plays guest PCM through QEMU's own audio
subsystem. Same architecture as the GL bridge (`../gles/`): a guest library
marshals calls into a command buffer, the device executes them synchronously
on the host. Not a model of the real CCR audio hardware.

## Files
- `ccr_audio_dev.h`: the ABI shared with guest code (registers, `CcrAudioCmd`,
  ops, formats). Guest copies must stay byte-identical (today:
  ccr-dev `apps/audiotest/ccr_audio_dev.h`).
- `ccr_audio_dev.c`: the sysbus shell (`ccr-audio`, 4 KiB at
  `CCR_AUDIO_MMIO_BASE` = 0x70002000, after ccr-gles 0x70000000 and
  ccr-hostfs 0x70001000). Reads the command + PCM blob from guest physical
  memory, calls `ccr_audio_host_exec`, writes `ret`/`status` back. Property
  `audiodev`; the board sets it from `-M ccr,audiodev=<id>`.
- `ccr_audio_host.c`: one QEMU voice (`audio_be_open_out`) per guest stream,
  fed from a per-stream ring buffer (`CCR_AUDIO_QUEUE_MS` = 500 ms) by the
  voice callback (`audio_be_write`). The backend is resolved on the first
  OPEN, so a VM that never plays audio never opens the host's audio system.

## Protocol (v1)
OPEN(rate, channels, fmt) -> stream id; WRITE(stream, PCM) -> bytes accepted
(whatever fits in the queue, whole frames; 0 when full: sleep and retry);
DRAIN(stream) -> bytes still queued (non-blocking, poll to 0); FLUSH; CLOSE.
Formats: S16LE, U8, S32LE; 1-8 channels; 4-192 kHz; up to 8 streams (QEMU's
mixer mixes them). The device never blocks the vCPU: pacing is the guest's
job, driven by WRITE's partial acceptance.

## Diagnostics
`qemu_log` (the VM's console log): one line per OPEN, and on CLOSE
`guest wrote N B, backend took N B (secs), dropped, underruns, callbacks,
peak, ch0 ~Hz` (peak and the zero-crossing frequency estimate are computed
over the samples actually handed to `audio_be_write`, S16 only; "underruns" =
voice callbacks that found the queue empty mid-stream). HMP `wavcapture
<file> <audiodev-id> 48000 16 2` / `stopcapture 0` records the backend's mixed
output to a WAV while it still plays.
