/*
 * ccr-audio: sysbus MMIO device feeding guest PCM command buffers to the host
 * audio path (ccr_audio_host_exec). See ccr_audio_dev.h for the interface;
 * same shape as hw/ccr/gles/gles_dev.c.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "ccr_audio_host.h"

OBJECT_DECLARE_SIMPLE_TYPE(CcrAudioState, CCR_AUDIO)

struct CcrAudioState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    AudioBackend *audio_be;     /* "audiodev" property; else QEMU's default */
};

static void ccr_audio_run(CcrAudioState *s, hwaddr base)
{
    CcrAudioCmd cmd;
    uint32_t ret = 0, status;
    uint8_t *data = NULL;

    if (address_space_read(&address_space_memory, base, MEMTXATTRS_UNSPECIFIED,
                           &cmd, sizeof(cmd)) != MEMTX_OK) {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-audio: unreadable cmd @0x%"HWADDR_PRIx"\n",
                      base);
        return;
    }
    cmd.op = le32_to_cpu(cmd.op);
    cmd.stream = le32_to_cpu(cmd.stream);
    for (int i = 0; i < 4; i++) {
        cmd.args[i] = le32_to_cpu(cmd.args[i]);
    }
    cmd.data_off = le32_to_cpu(cmd.data_off);
    cmd.data_len = le32_to_cpu(cmd.data_len);
    cmd.client = le32_to_cpu(cmd.client);

    if (cmd.data_len &&
        (cmd.data_off < sizeof(cmd) || cmd.data_off > CCR_AUDIO_MAX_BUF ||
         cmd.data_len > CCR_AUDIO_MAX_BUF - cmd.data_off)) {
        status = CCR_AUDIO_ST_BAD_CMD;
        goto done;
    }
    if (cmd.data_len) {
        data = g_try_malloc(cmd.data_len);
        if (!data || address_space_read(&address_space_memory, base + cmd.data_off,
                                        MEMTXATTRS_UNSPECIFIED, data,
                                        cmd.data_len) != MEMTX_OK) {
            status = CCR_AUDIO_ST_BAD_CMD;
            goto done;
        }
    }
    status = ccr_audio_host_exec(&s->audio_be, &cmd, data, &ret);
    if (status) {
        qemu_log("ccr-audio: client %u op %u stream %u status %u\n",
                 cmd.client, cmd.op, cmd.stream, status);
    }

done:
    g_free(data);
    ret = cpu_to_le32(ret);
    status = cpu_to_le32(status);
    address_space_write(&address_space_memory, base + offsetof(CcrAudioCmd, ret),
                        MEMTXATTRS_UNSPECIFIED, &ret, sizeof(ret));
    address_space_write(&address_space_memory, base + offsetof(CcrAudioCmd, status),
                        MEMTXATTRS_UNSPECIFIED, &status, sizeof(status));
}

static uint64_t ccr_audio_read(void *opaque, hwaddr addr, unsigned size)
{
    switch (addr) {
    case CCR_AUDIO_REG_ID:
        return CCR_AUDIO_ID_VALUE;
    case CCR_AUDIO_REG_VERSION:
        return CCR_AUDIO_VERSION_VALUE;
    default:
        return 0;
    }
}

static void ccr_audio_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    if (addr == CCR_AUDIO_REG_CMD_ADDR) {
        ccr_audio_run(CCR_AUDIO(opaque), (uint32_t)val);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "ccr-audio: bad write @0x%"HWADDR_PRIx"\n",
                      addr);
    }
}

static const MemoryRegionOps ccr_audio_ops = {
    .read = ccr_audio_read,
    .write = ccr_audio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void ccr_audio_init(Object *obj)
{
    CcrAudioState *s = CCR_AUDIO(obj);

    memory_region_init_io(&s->iomem, obj, &ccr_audio_ops, s, TYPE_CCR_AUDIO,
                          CCR_AUDIO_MMIO_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static const Property ccr_audio_properties[] = {
    DEFINE_AUDIO_PROPERTIES(CcrAudioState, audio_be),
};

static void ccr_audio_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    device_class_set_props(dc, ccr_audio_properties);
}

static const TypeInfo ccr_audio_info = {
    .name = TYPE_CCR_AUDIO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CcrAudioState),
    .instance_init = ccr_audio_init,
    .class_init = ccr_audio_class_init,
};

static void ccr_audio_register_types(void)
{
    type_register_static(&ccr_audio_info);
}

type_init(ccr_audio_register_types)
