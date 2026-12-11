/*
 * ccr-hostfs: export one host directory to the guest through a synchronous
 * MMIO command interface. See hostfs_dev.h for the ABI.
 *
 * This is a paravirtual device: it does not model any real CCR hardware.
 * It exists so a host directory can be read/written from inside the QNX
 * guest (e.g. firmware backup/restore, or a manually triggered software
 * update reading /fs/usb0) without emulating the real USB path. The real
 * path -- AM3517 MUSB-HDRC host + CPPI 4.1 DMA (hw/misc/omap3_usbotg.c,
 * still register-level only) -> io-usb -> devb-umass -> mcd -- is NOT
 * exercised: no USB enumeration, no "USB inserted" event, no
 * /dev/umass*. Anything that waits for a real insertion will not see
 * this. See investigations/qnx-panasonic-emulation/LOG.md (2026-12-10,
 * "host directory export") for why this route was chosen and what the
 * real-USB route would still need.
 *
 * Enabled with `-M ccr,hostfs=<dir>[,hostfs-readonly=on]` (hw/arm/ccr.c).
 *
 * Guest paths are confined to the exported directory: "."/".." and empty
 * components are rejected, and every path is checked with realpath()
 * (the existing target, or its parent for a name being created) to lie
 * inside the export, so host symlinks cannot point the guest elsewhere.
 * Only regular files and directories are visible.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "hostfs_dev.h"

#include <dirent.h>
#include <sys/statvfs.h>

OBJECT_DECLARE_SIMPLE_TYPE(CcrHostfsState, CCR_HOSTFS)

struct CcrHostfsState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    char *dir;          /* property: exported directory */
    bool readonly;      /* property */
    char *root;         /* realpath(dir) */
    size_t root_len;
};

static uint32_t errno_to_hostfs(int e)
{
    switch (e) {
    case 0:            return HOSTFS_OK;
    case ENOENT:       return HOSTFS_E_NOENT;
    case EEXIST:       return HOSTFS_E_EXIST;
    case ENOTDIR:      return HOSTFS_E_NOTDIR;
    case EISDIR:       return HOSTFS_E_ISDIR;
    case ENOTEMPTY:    return HOSTFS_E_NOTEMPTY;
    case EACCES:
    case EPERM:        return HOSTFS_E_ACCES;
    case EROFS:        return HOSTFS_E_ROFS;
    case ENOSPC:
    case EDQUOT:       return HOSTFS_E_NOSPC;
    case EINVAL:       return HOSTFS_E_INVAL;
    case ENAMETOOLONG: return HOSTFS_E_NAMETOOLONG;
    default:           return HOSTFS_E_IO;
    }
}

/* Is the (already canonical) host path inside the export? */
static bool hostfs_inside(CcrHostfsState *s, const char *real)
{
    return strncmp(real, s->root, s->root_len) == 0 &&
           (real[s->root_len] == '\0' || real[s->root_len] == '/');
}

/*
 * Guest-relative path -> host path (g_free'd by caller). For an existing
 * target its realpath must be inside the export; for a missing one its
 * parent's must be (the name may then be created).
 */
static uint32_t hostfs_resolve(CcrHostfsState *s, const char *rel, char **out)
{
    char **comps;
    uint32_t st = HOSTFS_OK;
    char *host, *real;

    *out = NULL;
    if (rel[0]) {
        comps = g_strsplit(rel, "/", -1);
        for (char **c = comps; *c; c++) {
            if (!**c || !strcmp(*c, ".") || !strcmp(*c, "..")) {
                st = HOSTFS_E_INVAL;
                break;
            }
            if (strlen(*c) > 255) {
                st = HOSTFS_E_NAMETOOLONG;
                break;
            }
        }
        g_strfreev(comps);
        if (st) {
            return st;
        }
        host = g_strconcat(s->root, "/", rel, NULL);
    } else {
        host = g_strdup(s->root);
    }

    real = realpath(host, NULL);
    if (real) {
        bool ok = hostfs_inside(s, real);

        free(real);
        if (!ok) {
            g_free(host);
            return HOSTFS_E_ACCES;
        }
    } else if (errno == ENOENT) {
        char *parent = g_path_get_dirname(host);
        char *preal = realpath(parent, NULL);
        bool ok = preal && hostfs_inside(s, preal);
        int e = errno;

        g_free(parent);
        free(preal);
        if (!ok) {
            g_free(host);
            return preal || e == ENOENT ? HOSTFS_E_NOENT : errno_to_hostfs(e);
        }
    } else {
        int e = errno;

        g_free(host);
        return errno_to_hostfs(e);
    }
    *out = host;
    return HOSTFS_OK;
}

/* stat() a resolved host path; only regular files and directories exist. */
static uint32_t hostfs_stat(const char *host, HostfsStat *hs)
{
    struct stat sb;

    if (stat(host, &sb) != 0) {
        return errno_to_hostfs(errno);
    }
    if (!S_ISDIR(sb.st_mode) && !S_ISREG(sb.st_mode)) {
        return HOSTFS_E_NOENT;
    }
    hs->size = cpu_to_le64(S_ISREG(sb.st_mode) ? sb.st_size : 0);
    hs->mode = cpu_to_le32((S_ISDIR(sb.st_mode) ? HOSTFS_S_IFDIR : HOSTFS_S_IFREG)
                           | (sb.st_mode & 07777));
    hs->nlink = cpu_to_le32(sb.st_nlink);
    hs->ino = cpu_to_le32((uint32_t)sb.st_ino);
    hs->mtime = cpu_to_le32((uint32_t)sb.st_mtime);
    hs->atime = cpu_to_le32((uint32_t)sb.st_atime);
    hs->ctime = cpu_to_le32((uint32_t)sb.st_ctime);
    return HOSTFS_OK;
}

static gint cmp_names(gconstpointer a, gconstpointer b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* READDIR: entry `idx` (sorted by name, only visible entries). */
static uint32_t hostfs_readdir(CcrHostfsState *s, const char *rel,
                               const char *host, uint64_t idx,
                               uint8_t *name_out, uint32_t *name_len,
                               HostfsStat *hs)
{
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    struct dirent *de;
    uint32_t st = HOSTFS_E_EOF;
    DIR *d = opendir(host);

    if (!d) {
        g_ptr_array_free(names, true);
        return errno_to_hostfs(errno);
    }
    while ((de = readdir(d))) {
        if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..") &&
            strlen(de->d_name) <= 255) {
            g_ptr_array_add(names, g_strdup(de->d_name));
        }
    }
    closedir(d);
    g_ptr_array_sort(names, cmp_names);

    /* Skip hidden (non-file/dir, or escaping symlink) entries while counting. */
    for (guint i = 0, vis = 0; i < names->len; i++) {
        const char *n = g_ptr_array_index(names, i);
        char *crel = rel[0] ? g_strconcat(rel, "/", n, NULL) : g_strdup(n);
        char *chost;
        HostfsStat tmp;
        bool visible = hostfs_resolve(s, crel, &chost) == HOSTFS_OK &&
                       hostfs_stat(chost, &tmp) == HOSTFS_OK;

        g_free(crel);
        g_free(chost);
        if (!visible) {
            continue;
        }
        if (vis++ == idx) {
            *name_len = strlen(n);
            memcpy(name_out, n, *name_len);
            *hs = tmp;
            st = HOSTFS_OK;
            break;
        }
    }
    g_ptr_array_free(names, true);
    return st;
}

static void hostfs_run(CcrHostfsState *s, hwaddr base)
{
    HostfsCmd cmd;
    char path[HOSTFS_PATH_MAX + 1], path2[HOSTFS_PATH_MAX + 1];
    char *host = NULL, *host2 = NULL;
    uint8_t *data = NULL;
    uint32_t st = HOSTFS_OK, ret_len = 0;
    bool write_data = false;
    int fd;

    if (address_space_read(&address_space_memory, base, MEMTXATTRS_UNSPECIFIED,
                           &cmd, sizeof(cmd)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-hostfs: unreadable cmd @0x%"
                      HWADDR_PRIx "\n", base);
        return;
    }
    cmd.op = le32_to_cpu(cmd.op);
    cmd.path_len = le32_to_cpu(cmd.path_len);
    cmd.path2_len = le32_to_cpu(cmd.path2_len);
    cmd.offset = le64_to_cpu(cmd.offset);
    cmd.len = le32_to_cpu(cmd.len);
    cmd.mode = le32_to_cpu(cmd.mode);
    cmd.flags = le32_to_cpu(cmd.flags);
    memset(&cmd.st, 0, sizeof(cmd.st));

    if (cmd.path_len > HOSTFS_PATH_MAX || cmd.path2_len > HOSTFS_PATH_MAX ||
        cmd.len > HOSTFS_DATA_MAX) {
        st = HOSTFS_E_BADCMD;
        goto done;
    }
    if (address_space_read(&address_space_memory, base + HOSTFS_PATH_OFF,
                           MEMTXATTRS_UNSPECIFIED, path, cmd.path_len) != MEMTX_OK ||
        address_space_read(&address_space_memory, base + HOSTFS_PATH2_OFF,
                           MEMTXATTRS_UNSPECIFIED, path2, cmd.path2_len) != MEMTX_OK) {
        st = HOSTFS_E_BADCMD;
        goto done;
    }
    path[cmd.path_len] = '\0';
    path2[cmd.path2_len] = '\0';
    if (strlen(path) != cmd.path_len || strlen(path2) != cmd.path2_len) {
        st = HOSTFS_E_INVAL;   /* embedded NUL */
        goto done;
    }
    st = hostfs_resolve(s, path, &host);
    if (st) {
        goto done;
    }

    if (s->readonly) {
        switch (cmd.op) {
        case HOSTFS_OP_WRITE: case HOSTFS_OP_CREATE: case HOSTFS_OP_TRUNCATE:
        case HOSTFS_OP_UNLINK: case HOSTFS_OP_MKDIR: case HOSTFS_OP_RMDIR:
        case HOSTFS_OP_RENAME:
            st = HOSTFS_E_ROFS;
            goto done;
        }
    }

    switch (cmd.op) {
    case HOSTFS_OP_STAT:
        st = hostfs_stat(host, &cmd.st);
        break;
    case HOSTFS_OP_READDIR:
        data = g_malloc(256);
        st = hostfs_readdir(s, path, host, cmd.offset, data, &ret_len, &cmd.st);
        write_data = st == HOSTFS_OK;
        break;
    case HOSTFS_OP_READ: {
        ssize_t n;

        if ((st = hostfs_stat(host, &cmd.st)) != HOSTFS_OK) {
            break;
        }
        if (le32_to_cpu(cmd.st.mode) & HOSTFS_S_IFDIR) {
            st = HOSTFS_E_ISDIR;
            break;
        }
        fd = open(host, O_RDONLY);
        if (fd < 0) {
            st = errno_to_hostfs(errno);
            break;
        }
        data = g_malloc(cmd.len ? cmd.len : 1);
        n = pread(fd, data, cmd.len, cmd.offset);
        st = n < 0 ? errno_to_hostfs(errno) : HOSTFS_OK;
        close(fd);
        ret_len = n < 0 ? 0 : n;
        write_data = ret_len > 0;
        break;
    }
    case HOSTFS_OP_WRITE: {
        ssize_t n;

        data = g_malloc(cmd.len ? cmd.len : 1);
        if (address_space_read(&address_space_memory, base + HOSTFS_DATA_OFF,
                               MEMTXATTRS_UNSPECIFIED, data, cmd.len) != MEMTX_OK) {
            st = HOSTFS_E_BADCMD;
            break;
        }
        fd = open(host, O_WRONLY);
        if (fd < 0) {
            st = errno_to_hostfs(errno);
            break;
        }
        n = pwrite(fd, data, cmd.len, cmd.offset);
        st = n < 0 ? errno_to_hostfs(errno) : HOSTFS_OK;
        close(fd);
        ret_len = n < 0 ? 0 : n;
        break;
    }
    case HOSTFS_OP_CREATE:
        fd = open(host, O_WRONLY | O_CREAT | O_NOFOLLOW |
                  ((cmd.flags & 1) ? O_EXCL : 0), cmd.mode & 0777);
        if (fd < 0) {
            st = errno_to_hostfs(errno);
        } else {
            close(fd);
        }
        break;
    case HOSTFS_OP_TRUNCATE:
        if (truncate(host, cmd.offset) != 0) {
            st = errno_to_hostfs(errno);
        }
        break;
    case HOSTFS_OP_UNLINK: {
        struct stat sb;

        if (lstat(host, &sb) == 0 && S_ISDIR(sb.st_mode)) {
            st = HOSTFS_E_ISDIR;
        } else if (unlink(host) != 0) {
            st = errno_to_hostfs(errno);
        }
        break;
    }
    case HOSTFS_OP_MKDIR:
        if (mkdir(host, cmd.mode & 0777) != 0) {
            st = errno_to_hostfs(errno);
        }
        break;
    case HOSTFS_OP_RMDIR:
        if (!path[0]) {
            st = HOSTFS_E_ACCES;   /* never the export root itself */
        } else if (rmdir(host) != 0) {
            st = errno_to_hostfs(errno);
        }
        break;
    case HOSTFS_OP_RENAME:
        if (!path[0] || !path2[0]) {
            st = HOSTFS_E_ACCES;
            break;
        }
        st = hostfs_resolve(s, path2, &host2);
        if (st == HOSTFS_OK && rename(host, host2) != 0) {
            st = errno_to_hostfs(errno);
        }
        break;
    case HOSTFS_OP_STATVFS: {
        struct statvfs vfs;

        if (statvfs(s->root, &vfs) != 0) {
            st = errno_to_hostfs(errno);
            break;
        }
        cmd.st.size = cpu_to_le64((uint64_t)vfs.f_blocks * vfs.f_frsize);
        cmd.st.ino = cpu_to_le32(MIN((uint64_t)vfs.f_bavail * vfs.f_frsize / 4096,
                                     UINT32_MAX));
        cmd.st.nlink = cpu_to_le32(vfs.f_frsize);
        break;
    }
    default:
        st = HOSTFS_E_BADCMD;
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-hostfs: unknown op %u\n", cmd.op);
        break;
    }

    if (write_data) {
        address_space_write(&address_space_memory, base + HOSTFS_DATA_OFF,
                            MEMTXATTRS_UNSPECIFIED, data, ret_len);
    }
done:
    g_free(host);
    g_free(host2);
    g_free(data);
    cmd.status = cpu_to_le32(st);
    cmd.ret_len = cpu_to_le32(ret_len);
    address_space_write(&address_space_memory, base + offsetof(HostfsCmd, status),
                        MEMTXATTRS_UNSPECIFIED, &cmd.status, sizeof(cmd.status));
    address_space_write(&address_space_memory, base + offsetof(HostfsCmd, ret_len),
                        MEMTXATTRS_UNSPECIFIED, &cmd.ret_len, sizeof(cmd.ret_len));
    address_space_write(&address_space_memory, base + offsetof(HostfsCmd, st),
                        MEMTXATTRS_UNSPECIFIED, &cmd.st, sizeof(cmd.st));
}

static uint64_t ccr_hostfs_read(void *opaque, hwaddr addr, unsigned size)
{
    CcrHostfsState *s = opaque;

    switch (addr) {
    case HOSTFS_REG_ID:
        return HOSTFS_ID_VALUE;
    case HOSTFS_REG_VERSION:
        return HOSTFS_VERSION_VALUE;
    case HOSTFS_REG_FLAGS:
        return s->readonly ? HOSTFS_FLAG_READONLY : 0;
    default:
        return 0;
    }
}

static void ccr_hostfs_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    if (addr == HOSTFS_REG_CMD_ADDR) {
        hostfs_run(CCR_HOSTFS(opaque), (uint32_t)val);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-hostfs: bad write @0x%" HWADDR_PRIx "\n",
                      addr);
    }
}

static const MemoryRegionOps ccr_hostfs_ops = {
    .read = ccr_hostfs_read,
    .write = ccr_hostfs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void ccr_hostfs_realize(DeviceState *dev, Error **errp)
{
    CcrHostfsState *s = CCR_HOSTFS(dev);
    struct stat sb;

    if (!s->dir || !s->dir[0]) {
        error_setg(errp, "ccr-hostfs: 'dir' property is required");
        return;
    }
    s->root = realpath(s->dir, NULL);
    if (!s->root || stat(s->root, &sb) != 0 || !S_ISDIR(sb.st_mode)) {
        error_setg(errp, "ccr-hostfs: '%s' is not an existing directory", s->dir);
        free(s->root);
        s->root = NULL;
        return;
    }
    s->root_len = strlen(s->root);
    if (s->root_len == 1) {
        s->root_len = 0;   /* exporting "/": every absolute path is inside */
    }
    memory_region_init_io(&s->iomem, OBJECT(dev), &ccr_hostfs_ops, s,
                          TYPE_CCR_HOSTFS, HOSTFS_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    info_report("ccr-hostfs: exporting %s (%s) at 0x%x", s->root,
                s->readonly ? "read-only" : "read-write", HOSTFS_MMIO_BASE);
}

static const Property ccr_hostfs_props[] = {
    DEFINE_PROP_STRING("dir", CcrHostfsState, dir),
    DEFINE_PROP_BOOL("readonly", CcrHostfsState, readonly, false),
};

static void ccr_hostfs_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ccr_hostfs_realize;
    device_class_set_props(dc, ccr_hostfs_props);
    dc->user_creatable = false;   /* created by the ccr machine (hostfs=) */
}

static const TypeInfo ccr_hostfs_info = {
    .name = TYPE_CCR_HOSTFS,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CcrHostfsState),
    .class_init = ccr_hostfs_class_init,
};

static void ccr_hostfs_register_types(void)
{
    type_register_static(&ccr_hostfs_info);
}

type_init(ccr_hostfs_register_types)
