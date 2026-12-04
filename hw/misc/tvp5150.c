/*
 * TI TVP5150(AM1) analog video decoder emulation.
 *
 * I2C1/0x5c was found NACKing continuously (user asked whether it
 * could be an MPR121 capacitive touch sensor -- it isn't). Traced
 * `/dev/i2c1`'s openers in `fs0.img` to `/mp/apps/SS_RVC` ("Rear View
 * Camera"), whose own strings (`initTVP5150`, `TVP5150Power`,
 * `TVPConfigRegs`, `"TVP5150 reg#=0x%x, regval=0x%x"`) unambiguously
 * name the real chip: it's the composite-video decoder that digitizes
 * the backup camera's analog feed for the VPFE capture pipeline, not
 * a touch sensor at all.
 *
 * Address and register map confirmed against the real datasheet
 * (SLES209E, "TVP5150AM1 NTSC/PAL/SECAM Video Decoder", Nov 2007 -
 * Oct 2011): 7-bit address `1011100` = 0x5C when I2CSEL (YOUT7) is
 * pulled low (0x5D if high -- this board only ever probes 0x5C, so
 * only that address is wired here). Register access is a plain
 * register-address-then-data-byte I2C protocol (write: 2-byte
 * transaction [reg, value]; read: 1-byte-write-then-1-byte-read
 * combined transaction) -- exactly matching `SS_RVC`'s own decompiled
 * `FUN_0010ac2c`/`FUN_0010a0d0` wrapper functions
 * (`i2c write/read device, addr 0x5c, speed 50000`).
 *
 * `SS_RVC`'s real `initTVP5150` (`FUN_0010aff8`) writes, in order:
 * reg 0x01=0x14 (Analog Channel Controls), 0x02=0x38 (Operation Mode
 * Controls), 0x03=0x6D (Miscellaneous Controls), 0x0F=0x00
 * (Configuration Shared Pins #2), 0x0D=0x07 (Configuration Shared
 * Pins #1) -- all plain writable control registers, stored verbatim
 * here, same as real hardware. Its channel-select logic
 * (`FUN_00109ed0`) writes reg 0x00 (Video Input Source Selection #1)
 * with small values (0/2/8/0xA) selecting composite input/channel;
 * also just stored verbatim. Its only read
 * (`FUN_0010a168`, matching the `TVP_Sync_Locked` naming) reads
 * Status Register #1 (0x88) and checks bits 1+2 (HSYNC lock, VSYNC
 * lock per the datasheet's own bit table) -- this model reports those
 * locked (plus color-subcarrier lock, bit 3) and TV mode (bit 0 = 0),
 * i.e. "a valid composite signal is present and locked," since there
 * is no real backup-camera signal source to model the absence of one
 * from -- a real approximation of "camera connected and working," not
 * a fabricated pass/fail flag (same standard as the TPS6507x ADC
 * model's AD_IN4 "healthy circuit" value). Device ID (0x80/0x81) is
 * implemented as the real fixed 0x51/0x50 the datasheet documents (so
 * together they read as "5150", the chip's own part number) since
 * it's a trivial, real, standard identification readback a probe
 * could reasonably check, even though no consumer doing so was found
 * in `SS_RVC`'s decompile. Every other register is a plain
 * read/write byte store, matching real hardware for the many control
 * registers this board's driver touches (brightness/contrast tuning,
 * channel enables) with no documented status/side-effect semantics
 * this emulation needs to reproduce.
 */

#include "qemu/osdep.h"
#include "hw/i2c/i2c.h"
#include "qom/object.h"

/* Set to 1 to trace register access to stderr, same convention as
 * SGX_DEBUG/MCBSP_DEBUG/OMAP_I2C_DEBUG/TPS6507X_ADC_DEBUG elsewhere
 * in this port. */
#define TVP5150_DEBUG 0

#define TYPE_TVP5150 "tvp5150"
OBJECT_DECLARE_SIMPLE_TYPE(TVP5150State, TVP5150)

#define REG_DEVICE_ID_MSB  0x80
#define REG_DEVICE_ID_LSB  0x81
#define REG_STATUS_1       0x88
#define REG_STATUS_2       0x89
#define REG_STATUS_3       0x8a
#define REG_STATUS_4       0x8b
#define REG_STATUS_5       0x8c

/* Status Register #1 bits (datasheet 3.21.49): report HSYNC lock
 * (bit1), VSYNC lock (bit2), and color subcarrier lock (bit3) all
 * set, TV/VCR=TV (bit0=0), no lost-lock-since-last-read (bit4=0). */
#define STATUS_1_LOCKED  ((1 << 1) | (1 << 2) | (1 << 3))

struct TVP5150State {
    I2CSlave parent_obj;

    uint8_t regs[256];
    int reg_addr;   /* register addressed this transaction, -1 = none yet */
};

static bool tvp5150_reg_is_readonly(uint8_t reg)
{
    switch (reg) {
    case REG_DEVICE_ID_MSB:
    case REG_DEVICE_ID_LSB:
    case REG_STATUS_1:
    case REG_STATUS_2:
    case REG_STATUS_3:
    case REG_STATUS_4:
    case REG_STATUS_5:
        return true;
    default:
        return false;
    }
}

static uint8_t tvp5150_read_reg(TVP5150State *s, uint8_t reg)
{
    switch (reg) {
    case REG_DEVICE_ID_MSB:
        return 0x51;
    case REG_DEVICE_ID_LSB:
        return 0x50;
    case REG_STATUS_1:
        return STATUS_1_LOCKED;
    case REG_STATUS_2:
    case REG_STATUS_3:
    case REG_STATUS_4:
    case REG_STATUS_5:
        /* No fault/interrupt condition latched -- see file header. */
        return 0;
    default:
        return s->regs[reg];
    }
}

static int tvp5150_event(I2CSlave *i2c, enum i2c_event event)
{
    TVP5150State *s = TVP5150(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->reg_addr = -1;
        break;
    case I2C_START_RECV:
        /* Repeated-start read reuses the register address latched by
         * the send phase of this same transaction, matching SS_RVC's
         * combined write-1-byte-then-read-1-byte access pattern. */
        break;
    case I2C_FINISH:
    case I2C_NACK:
        break;
    default:
        return -1;
    }
    return 0;
}

static int tvp5150_send(I2CSlave *i2c, uint8_t data)
{
    TVP5150State *s = TVP5150(i2c);

    if (s->reg_addr < 0) {
        s->reg_addr = data;
#if TVP5150_DEBUG
        fprintf(stderr, "TVP5150_DEBUG: send reg_addr=0x%02x\n", data);
#endif
    } else {
        bool ro = tvp5150_reg_is_readonly((uint8_t)s->reg_addr);
#if TVP5150_DEBUG
        fprintf(stderr, "TVP5150_DEBUG: write reg=0x%02x data=0x%02x%s\n",
                s->reg_addr, data, ro ? " (read-only, ignored)" : "");
#endif
        if (!ro) {
            s->regs[(uint8_t)s->reg_addr] = data;
        }
    }
    return 0;
}

static uint8_t tvp5150_recv(I2CSlave *i2c)
{
    TVP5150State *s = TVP5150(i2c);
    uint8_t val;

    if (s->reg_addr < 0) {
        return 0;
    }
    val = tvp5150_read_reg(s, (uint8_t)s->reg_addr);
#if TVP5150_DEBUG
    fprintf(stderr, "TVP5150_DEBUG: read reg=0x%02x -> 0x%02x\n",
            s->reg_addr, val);
#endif
    return val;
}

static void tvp5150_realize(DeviceState *dev, Error **errp)
{
    TVP5150State *s = TVP5150(dev);

    memset(s->regs, 0, sizeof(s->regs));
    /* Datasheet defaults for the two registers SS_RVC's init sequence
     * doesn't immediately overwrite but other paths read first. */
    s->regs[0x01] = 0x15; /* Analog Channel Controls default */
    s->regs[0x02] = 0x00; /* Operation Mode Controls default */
    s->regs[0x03] = 0x01; /* Miscellaneous Controls default */
    s->reg_addr = -1;
}

static void tvp5150_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = tvp5150_realize;
    sc->event = tvp5150_event;
    sc->send = tvp5150_send;
    sc->recv = tvp5150_recv;
}

static const TypeInfo tvp5150_info = {
    .name = TYPE_TVP5150,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(TVP5150State),
    .class_init = tvp5150_class_init,
};

static void tvp5150_register_types(void)
{
    type_register_static(&tvp5150_info);
}

type_init(tvp5150_register_types)
