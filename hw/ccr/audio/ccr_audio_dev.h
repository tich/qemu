/*
 * ccr-audio: MMIO command-submission device for guest PCM output (high-level
 * emulation of the head unit's audio path, same transport as ccr-gles:
 * hw/ccr/gles/gles_dev.h). Paravirtual, NOT a model of real CCR hardware.
 * This header is the ABI contract shared with guest code: it only needs
 * <stdint.h>. Keep the guest's vendored copies byte-identical.
 *
 * Guest usage: put a CcrAudioCmd at offset 0 of a physically contiguous
 * buffer (<= CCR_AUDIO_MAX_BUF), PCM data (if any) at data_off, and write the
 * buffer's PHYSICAL address to CCR_AUDIO_REG_CMD_ADDR. The device executes
 * synchronously before the write completes (no IRQ) and writes ret/status
 * back into the buffer. Map the MMIO page and the buffer uncached.
 *
 * The device never blocks: each stream has a host-side queue
 * (CCR_AUDIO_QUEUE_MS of audio) drained by QEMU's audio backend in real time.
 * WRITE takes what fits and returns the count (0 when full: sleep a few ms
 * and retry the rest); DRAIN returns how many bytes are still queued (poll
 * until 0). All fields little-endian.
 *
 * Ownership: set `client` to the caller's pid on every command; a stream only
 * accepts commands from the client that opened it. A stream whose queue is
 * empty and that has seen no command for 30 s of guest time is closed by the
 * device (its owner is presumed dead without CLOSE); its next command then
 * fails with CCR_AUDIO_ST_EXEC_FAIL, and an owner that was merely idle opens
 * a new stream.
 */
#ifndef HW_CCR_AUDIO_DEV_H
#define HW_CCR_AUDIO_DEV_H

#include <stdint.h>

#define CCR_AUDIO_MMIO_BASE      0x70002000u  /* after ccr-gles, ccr-hostfs */
#define CCR_AUDIO_MMIO_SIZE      0x1000u

#define CCR_AUDIO_REG_CMD_ADDR   0x00  /* W: phys addr of CcrAudioCmd, executes */
#define CCR_AUDIO_REG_ID         0x04  /* R: CCR_AUDIO_ID_VALUE */
#define CCR_AUDIO_REG_VERSION    0x08  /* R: CCR_AUDIO_VERSION_VALUE */

#define CCR_AUDIO_ID_VALUE       0x41554431u /* 'AUD1' */
#define CCR_AUDIO_VERSION_VALUE  1u

#define CCR_AUDIO_MAX_BUF        (1u * 1024 * 1024)
#define CCR_AUDIO_DATA_OFF       64u   /* customary data offset (any >= 48 works) */
#define CCR_AUDIO_MAX_STREAMS    8
#define CCR_AUDIO_QUEUE_MS       500

enum CcrAudioOp {
    CCR_AUDIO_OP_NOP = 0,
    CCR_AUDIO_OP_OPEN,   /* a0=rate (Hz) a1=channels (1..8) a2=CCR_AUDIO_FMT_*
                          * ret = stream id (1..MAX_STREAMS) */
    CCR_AUDIO_OP_WRITE,  /* stream, data = interleaved PCM (whole frames)
                          * ret = bytes accepted (whole frames, may be < len) */
    CCR_AUDIO_OP_DRAIN,  /* stream; ret = bytes still queued (non-blocking) */
    CCR_AUDIO_OP_FLUSH,  /* stream; drop everything queued */
    CCR_AUDIO_OP_CLOSE,  /* stream; drop the queue, close the voice */
};

enum CcrAudioFmt {
    CCR_AUDIO_FMT_S16LE = 0,
    CCR_AUDIO_FMT_U8    = 1,
    CCR_AUDIO_FMT_S32LE = 2,
};

#define CCR_AUDIO_ST_OK          0
#define CCR_AUDIO_ST_EXEC_FAIL   1  /* bad stream / args, no audio backend */
#define CCR_AUDIO_ST_BAD_CMD     2  /* bad offsets / lengths / op */

/* 12 x u32 = 48 bytes. data_off is bytes from the start of this struct. */
typedef struct CcrAudioCmd {
    uint32_t op;
    uint32_t stream;
    uint32_t args[4];
    uint32_t data_off;
    uint32_t data_len;
    uint32_t ret;       /* written by device */
    uint32_t status;    /* written by device */
    uint32_t client;    /* opaque per-process id (guest pid) */
    uint32_t reserved;
} CcrAudioCmd;

#define TYPE_CCR_AUDIO "ccr-audio"

#ifdef QEMU_BUILD_BUG_ON /* QEMU-only check */
QEMU_BUILD_BUG_ON(sizeof(CcrAudioCmd) != 48);
#endif

#endif
