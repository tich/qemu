/*
 * ccr-gles: sysbus MMIO device feeding guest-built GLES command buffers to
 * the host renderer (gles_host_exec). See gles_dev.h for the interface.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "gles_dev.h"
#include "gles_wire.h"

OBJECT_DECLARE_SIMPLE_TYPE(CcrGlesState, CCR_GLES)

#define MAX_SEEN_CLIENTS 256

struct CcrGlesState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    uint32_t seen[MAX_SEEN_CLIENTS];
    unsigned nseen;
};

static void ccr_gles_note_client(CcrGlesState *s, uint32_t client)
{
    for (unsigned i = 0; i < s->nseen; i++) {
        if (s->seen[i] == client) {
            return;
        }
    }
    if (s->nseen < MAX_SEEN_CLIENTS) {
        s->seen[s->nseen++] = client;
    }
    qemu_log("ccr-gles: new client %u\n", client);
}

static bool range_ok(uint32_t off, uint32_t len)
{
    return off <= CCR_GLES_MAX_BUF && len <= CCR_GLES_MAX_BUF - off;
}

static void ccr_gles_run(CcrGlesState *s, hwaddr base)
{
    GlhDevCmd cmd;
    uint32_t ret = 0, status = CCR_GLES_ST_OK;
    uint8_t *in = NULL, *out = NULL;
    size_t out_len = 0;
    MemTxResult r;

    r = address_space_read(&address_space_memory, base, MEMTXATTRS_UNSPECIFIED,
                           &cmd, sizeof(cmd));
    if (r != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-gles: unreadable cmd @0x%"HWADDR_PRIx"\n",
                      base);
        return;
    }
    cmd.op = le32_to_cpu(cmd.op);
    cmd.nargs = le32_to_cpu(cmd.nargs);
    for (int i = 0; i < CCR_GLES_MAX_ARGS; i++) {
        cmd.args[i] = le32_to_cpu(cmd.args[i]);
    }
    cmd.in_off = le32_to_cpu(cmd.in_off);
    cmd.in_len = le32_to_cpu(cmd.in_len);
    cmd.out_off = le32_to_cpu(cmd.out_off);
    cmd.out_cap = le32_to_cpu(cmd.out_cap);
    cmd.client = le32_to_cpu(cmd.client);

    ccr_gles_note_client(s, cmd.client);

    if (cmd.nargs > CCR_GLES_MAX_ARGS ||
        !range_ok(cmd.in_off, cmd.in_len) ||
        !range_ok(cmd.out_off, cmd.out_cap)) {
        status = CCR_GLES_ST_BAD_CMD;
        goto done;
    }
    if (cmd.in_len) {
        in = g_try_malloc(cmd.in_len);
        if (!in || address_space_read(&address_space_memory,
                                      base + cmd.in_off, MEMTXATTRS_UNSPECIFIED,
                                      in, cmd.in_len) != MEMTX_OK) {
            status = CCR_GLES_ST_BAD_CMD;
            goto done;
        }
    }
    if (cmd.out_cap) {
        out = g_try_malloc0(cmd.out_cap);
        if (!out) {
            status = CCR_GLES_ST_BAD_CMD;
            goto done;
        }
        out_len = cmd.out_cap;
    }

    /* TODO(per-client contexts): pass cmd.client to the host renderer. */
    if (gles_host_exec(cmd.op, cmd.args, cmd.nargs, in, cmd.in_len,
                       out, out_len, &ret) != 0) {
        status = CCR_GLES_ST_EXEC_FAIL;
    }
    {   /* diagnostics: log failed commands */
        static uint64_t ncmds;

        ncmds++;
        if (status) {
            qemu_log("ccr-gles: client %u cmd #%" PRIu64 " op %u status %u\n",
                     cmd.client, ncmds, cmd.op, status);
        }
    }
    if (out && address_space_write(&address_space_memory, base + cmd.out_off,
                                   MEMTXATTRS_UNSPECIFIED, out, out_len)
        != MEMTX_OK) {
        status = CCR_GLES_ST_BAD_CMD;
    }

done:
    g_free(in);
    g_free(out);
    ret = cpu_to_le32(ret);
    status = cpu_to_le32(status);
    address_space_write(&address_space_memory,
                        base + offsetof(GlhDevCmd, ret),
                        MEMTXATTRS_UNSPECIFIED, &ret, sizeof(ret));
    address_space_write(&address_space_memory,
                        base + offsetof(GlhDevCmd, status),
                        MEMTXATTRS_UNSPECIFIED, &status, sizeof(status));
}

static uint64_t ccr_gles_read(void *opaque, hwaddr addr, unsigned size)
{
    switch (addr) {
    case CCR_GLES_REG_ID:
        return CCR_GLES_ID_VALUE;
    case CCR_GLES_REG_VERSION:
        return CCR_GLES_VERSION_VALUE;
    default:
        return 0;
    }
}

static void ccr_gles_write(void *opaque, hwaddr addr, uint64_t val,
                           unsigned size)
{
    if (addr == CCR_GLES_REG_CMD_ADDR) {
        ccr_gles_run(CCR_GLES(opaque), (uint32_t)val);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-gles: bad write @0x%"HWADDR_PRIx"\n",
                      addr);
    }
}

static const MemoryRegionOps ccr_gles_ops = {
    .read = ccr_gles_read,
    .write = ccr_gles_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void ccr_gles_init(Object *obj)
{
    CcrGlesState *s = CCR_GLES(obj);

    memory_region_init_io(&s->iomem, obj, &ccr_gles_ops, s, TYPE_CCR_GLES,
                          CCR_GLES_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static const TypeInfo ccr_gles_info = {
    .name = TYPE_CCR_GLES,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CcrGlesState),
    .instance_init = ccr_gles_init,
};

static void ccr_gles_register_types(void)
{
    type_register_static(&ccr_gles_info);
}

type_init(ccr_gles_register_types)
