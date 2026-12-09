/*
 * ccr-gles: MMIO command-submission device for the guest-side GLES libs.
 * This header is shared with guest code: it only needs <stdint.h>.
 *
 * Guest usage: fill a GlhDevCmd (+ in/out blobs) in a physically contiguous
 * buffer (<= 16 MiB), write its PHYSICAL address to CCR_GLES_REG_CMD_ADDR.
 * The device executes synchronously before the write completes; read ret,
 * status and the out blob back from the buffer afterwards. No IRQ.
 * Map the 4 KiB MMIO page device/strongly-ordered (uncached, non-bufferable),
 * and make sure the command buffer is flushed from the D-cache (or mapped
 * uncached) before the write, and invalidated before reading results.
 */
#ifndef HW_CCR_GLES_DEV_H
#define HW_CCR_GLES_DEV_H

#include <stdint.h>

#define CCR_GLES_MMIO_BASE      0x70000000u
#define CCR_GLES_MMIO_SIZE      0x1000u

#define CCR_GLES_REG_CMD_ADDR   0x00  /* W: phys addr of GlhDevCmd, executes */
#define CCR_GLES_REG_ID         0x04  /* R: CCR_GLES_ID_VALUE */
#define CCR_GLES_REG_VERSION    0x08  /* R: CCR_GLES_VERSION_VALUE */

#define CCR_GLES_ID_VALUE       0x474c4553u /* 'GLES' */
#define CCR_GLES_VERSION_VALUE  1u

#define CCR_GLES_MAX_BUF        (16u * 1024 * 1024)
#define CCR_GLES_MAX_ARGS       12

#define CCR_GLES_ST_OK          0
#define CCR_GLES_ST_EXEC_FAIL   1  /* gles_host_exec failed / unknown op */
#define CCR_GLES_ST_BAD_CMD     2  /* bad nargs / offsets / lengths */

/* 21 x u32 = 84 bytes (listed fields; brief said 22/88 but fields sum to 21), little-endian. in/out offsets are bytes from the
 * start of this struct (buffer start). */
typedef struct GlhDevCmd {
    uint32_t op;
    uint32_t nargs;
    uint32_t args[CCR_GLES_MAX_ARGS];
    uint32_t in_off;
    uint32_t in_len;
    uint32_t out_off;
    uint32_t out_cap;
    uint32_t ret;       /* written by device */
    uint32_t status;    /* written by device */
    uint32_t client;    /* opaque per-process id (guest pid) */
} GlhDevCmd;

#define TYPE_CCR_GLES "ccr-gles"

#ifdef QEMU_BUILD_BUG_ON /* QEMU-only check */
QEMU_BUILD_BUG_ON(sizeof(GlhDevCmd) != 84);
#endif

#endif
