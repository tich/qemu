/*
 * ccr-hostfs: MMIO device exposing one host directory to the guest as a
 * simple path-based file service. Paravirtual, NOT a model of any real
 * CCR hardware: the guest side is a small QNX resource manager
 * (ccr-dev's guest/hostfs/ccr_hostfs.c) that mounts it (default
 * /fs/usb0). Same transport pattern as ccr-gles (hw/ccr/gles/gles_dev.h).
 *
 * This header is the ABI contract shared with guest code: it only needs
 * <stdint.h>. Keep the guest's vendored copy byte-identical.
 *
 * Guest usage: fill a HostfsCmd at offset 0 of a physically contiguous
 * buffer of HOSTFS_BUF_SIZE bytes (paths at HOSTFS_PATH_OFF /
 * HOSTFS_PATH2_OFF, data at HOSTFS_DATA_OFF), then write the buffer's
 * PHYSICAL address to HOSTFS_REG_CMD_ADDR. The device executes the whole
 * command before the MMIO write completes (no IRQ, no async state) and
 * writes status/ret_len/stat/data back into the buffer. Map the buffer
 * uncached (or flush/invalidate around the write).
 *
 * Paths are relative to the exported root, '/'-separated, without a
 * leading '/', not NUL-terminated (length in path_len); "" is the root.
 * The device rejects "." / ".." / empty components and anything that
 * resolves (through host symlinks) outside the exported root.
 * All fields little-endian.
 */
#ifndef HW_CCR_HOSTFS_DEV_H
#define HW_CCR_HOSTFS_DEV_H

#include <stdint.h>

#define HOSTFS_MMIO_BASE        0x70001000u   /* page after ccr-gles */
#define HOSTFS_MMIO_SIZE        0x1000u

#define HOSTFS_REG_CMD_ADDR     0x00  /* W: phys addr of the buffer, executes */
#define HOSTFS_REG_ID           0x04  /* R: HOSTFS_ID_VALUE */
#define HOSTFS_REG_VERSION      0x08  /* R: HOSTFS_VERSION_VALUE */
#define HOSTFS_REG_FLAGS        0x0c  /* R: HOSTFS_FLAG_* */

#define HOSTFS_ID_VALUE         0x48465331u   /* 'HFS1' */
#define HOSTFS_VERSION_VALUE    1u
#define HOSTFS_FLAG_READONLY    0x1u          /* export is read-only */

/* Buffer layout (offsets from the buffer start). */
#define HOSTFS_PATH_MAX         1024u
#define HOSTFS_PATH_OFF         0x100u
#define HOSTFS_PATH2_OFF        (HOSTFS_PATH_OFF + HOSTFS_PATH_MAX)
#define HOSTFS_DATA_OFF         0x1000u
#define HOSTFS_DATA_MAX         0x10000u      /* 64 KiB per READ/WRITE */
#define HOSTFS_BUF_SIZE         (HOSTFS_DATA_OFF + HOSTFS_DATA_MAX)

enum {
    HOSTFS_OP_STAT     = 1,  /* path -> st */
    HOSTFS_OP_READDIR  = 2,  /* path, offset=entry index -> name in data
                              * (ret_len bytes), st; HOSTFS_E_EOF past end.
                              * Entries are sorted by name, "." and ".."
                              * are not listed. */
    HOSTFS_OP_READ     = 3,  /* path, offset, len (<= DATA_MAX) -> data,
                              * ret_len (0 at/after EOF) */
    HOSTFS_OP_WRITE    = 4,  /* path, offset, len data bytes -> ret_len */
    HOSTFS_OP_CREATE   = 5,  /* path, mode (perm bits); flags bit0 = excl.
                              * Creates an empty regular file if missing. */
    HOSTFS_OP_TRUNCATE = 6,  /* path, offset = new size */
    HOSTFS_OP_UNLINK   = 7,  /* path (regular file) */
    HOSTFS_OP_MKDIR    = 8,  /* path, mode */
    HOSTFS_OP_RMDIR    = 9,  /* path (empty directory) */
    HOSTFS_OP_RENAME   = 10, /* path (old) -> path2 (new) */
    HOSTFS_OP_STATVFS  = 11, /* -> st.size = total bytes, st.ino = free
                              * bytes / 4096 (clamped), st.nlink = block
                              * size */
};

/* Status codes: protocol-level, NOT host or guest errno values (macOS and
 * QNX number errno differently); each side maps them. */
enum {
    HOSTFS_OK          = 0,
    HOSTFS_E_NOENT     = 1,
    HOSTFS_E_EXIST     = 2,
    HOSTFS_E_NOTDIR    = 3,
    HOSTFS_E_ISDIR     = 4,
    HOSTFS_E_NOTEMPTY  = 5,
    HOSTFS_E_ACCES     = 6,
    HOSTFS_E_ROFS      = 7,
    HOSTFS_E_NOSPC     = 8,
    HOSTFS_E_INVAL     = 9,   /* bad path / bad arguments */
    HOSTFS_E_NAMETOOLONG = 10,
    HOSTFS_E_IO        = 11,  /* anything else */
    HOSTFS_E_EOF       = 12,  /* READDIR past the last entry */
    HOSTFS_E_BADCMD    = 13,  /* unknown op / malformed command */
};

/* File type in HostfsStat.mode: the POSIX S_IFMT values (identical on
 * macOS and QNX) -- only these two are ever reported; other host file
 * types are hidden. Low 12 bits = permission bits. */
#define HOSTFS_S_IFDIR          0040000u
#define HOSTFS_S_IFREG          0100000u

typedef struct HostfsStat {
    uint64_t size;
    uint32_t mode;
    uint32_t nlink;
    uint32_t ino;        /* low 32 bits of the host inode */
    uint32_t mtime;      /* seconds since the epoch */
    uint32_t atime;
    uint32_t ctime;
} HostfsStat;            /* 32 bytes */

typedef struct HostfsCmd {
    uint32_t op;
    uint32_t status;     /* written by device */
    uint32_t path_len;
    uint32_t path2_len;
    uint64_t offset;
    uint32_t len;
    uint32_t ret_len;    /* written by device */
    uint32_t mode;
    uint32_t flags;
    HostfsStat st;       /* written by device (STAT, READDIR, STATVFS) */
} HostfsCmd;             /* 72 bytes, < HOSTFS_PATH_OFF */

#define TYPE_CCR_HOSTFS "ccr-hostfs"

#ifdef QEMU_BUILD_BUG_ON /* QEMU-only checks */
QEMU_BUILD_BUG_ON(sizeof(HostfsStat) != 32);
QEMU_BUILD_BUG_ON(sizeof(HostfsCmd) != 72);
#endif

#endif
