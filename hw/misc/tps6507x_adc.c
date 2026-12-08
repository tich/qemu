/*
 * TI TPS6507x PMIC -- integrated ADC emulation (ADC sub-block only).
 *
 * This board's real `SS_TSI` process (/mp/apps/SS_TSI, @0x48 on I2C3)
 * was found continuously NACKing against an unmodeled chip, then --
 * after two wrong guesses, TSC2007 and ADS7828 (both ruled out: they
 * use a single ADC-function command byte with no addressable register
 * map at all, which doesn't match SS_TSI's observed write(reg,val)/
 * poll(reg)/read(reg) behavior against registers 7,8,9,10) -- the
 * user correctly identified the real chip as a TPS6507x. Confirmed
 * register-for-register and bit-for-bit against the real datasheet
 * (SLVS950I, "TPS65070, TPS65072, TPS65073, TPS650731, TPS650732",
 * Rev. I, Jul 2009 - May 2018, section 10.6):
 *
 *   - 7-bit I2C address 1001000 = 0x48 (section 10.5) -- exact match.
 *   - Register 0x07 = ADCONFIG: bit7 AD_ENABLE, bit6 CONVERSION START
 *     (self-clearing), bit5 END OF CONVERSION, bit4 VREF_ENABLE,
 *     bits3-0 INPUT SELECT.
 *   - Register 0x08 = TSCMODE: bits2-0 TSC_M<2:0>; value 110 = "A/D,
 *     voltage measurement with ADC" (not a touch-screen mode).
 *   - Register 0x09 = ADRESULT_1: AD_BIT7..AD_BIT0 (result low byte).
 *   - Register 0x0A = ADRESULT_2: bits1-0 = AD_BIT9:AD_BIT8 (result
 *     high 2 bits), bits7-2 always read 0.
 *
 * SS_TSI's init writes ADCONFIG=0x03 then 0xC3 (=0x03|0xC0): AD_ENABLE
 * =1, CONVERSION START=1, INPUT SELECT=0011 -- the datasheet's own
 * input-select table maps 0011 to "voltage at AD_IN4, 2.25V full
 * scale", which is exactly the 2.25V reference this project already
 * decompiled out of SS_TSI's scaling constant. It polls ADCONFIG for
 * bit 0x20 (END OF CONVERSION) and reads the 10-bit result from
 * ADRESULT_2:ADRESULT_1. See investigations/qnx-panasonic-emulation/
 * LOG.md, 2026-12-03, "TPS6507x ADC identification confirmed" entry.
 *
 * AD_IN4 is not a touch sensor -- per SS_TSI's own strings
 * ("TSI : AD_IN(%d):can not obtain value from tps chip...",
 * "TSI_DTC_B2625_SHRT_TO_BAT/SHRT_TO_GND/OPEN") it's the backlight
 * PWM dimming circuit's feedback voltage, monitored for short/open
 * diagnostics. This model has no real dimming-circuit schematic to
 * derive an exact healthy voltage from, so it reports a representative
 * mid-scale value safely inside all three fault thresholds (not 0 =
 * open, not full-scale = short-to-battery) -- a real approximation of
 * "circuit present and working", not a fabricated pass/fail flag. Only
 * the ADC register subset SS_TSI actually touches is implemented; the
 * rest of the real chip (buck/LDO regulators, charger, touch-screen
 * controller sub-modes) has no observed consumer on this board's boot
 * path, so there's no evidence yet to implement it.
 */

#include "qemu/osdep.h"
#include "hw/i2c/i2c.h"
#include "qom/object.h"

#define TYPE_TPS6507X_ADC "tps6507x-adc"
OBJECT_DECLARE_SIMPLE_TYPE(TPS6507xADCState, TPS6507X_ADC)

#define REG_ADCONFIG    0x07
#define REG_TSCMODE     0x08
#define REG_ADRESULT_1  0x09
#define REG_ADRESULT_2  0x0a

#define ADCONFIG_AD_ENABLE     (1 << 7)
#define ADCONFIG_CONV_START    (1 << 6)
#define ADCONFIG_EOC           (1 << 5)
#define ADCONFIG_VREF_ENABLE   (1 << 4)
#define ADCONFIG_INPUT_SELECT  0x0f

/* AD_IN4 (input select 0011), 2.25V full scale, 10-bit code.
 * Representative "healthy dimming circuit" voltage -- see file
 * header. ~1.1V out of 2.25V full scale. */
#define AD_IN4_HEALTHY_CODE  500

/* Inside MICM's "normal" window (0x21..0x1d4) -- see tps6507x_adc_sample(). */
#define AD_MIC_NORMAL_CODE  250

struct TPS6507xADCState {
    I2CSlave parent_obj;

    uint8_t adconfig;
    uint8_t tscmode;
    uint16_t adresult;   /* 10-bit, 0-1023 */

    int reg_addr;        /* register addressed this transaction, -1 = none yet */
};

static uint16_t tps6507x_adc_sample(unsigned input_select)
{
    switch (input_select) {
    case 0x3: /* AD_IN4 -- dimming circuit feedback, see file header */
        return AD_IN4_HEALTHY_CODE;
    default:
        /*
         * Other channels: MMP_DIAG's mic manager (MICM, FUN_001065b4)
         * reads two of them and classifies the mic line: <=0x20 short
         * to ground, [0x1d5,0x1f5) open, >=0x1f5 (or 2nd reading
         * >=0x1ec) short to battery, otherwise normal. 512 (the old
         * mid-scale default) is "short to battery" and made the guest
         * raise DTC B2625; report a value in the normal window instead
         * (a healthy, biased mic line).
         */
        return AD_MIC_NORMAL_CODE;
    }
}

static uint8_t tps6507x_adc_read_reg(TPS6507xADCState *s, uint8_t reg)
{
    switch (reg) {
    case REG_ADCONFIG:
        return s->adconfig;
    case REG_TSCMODE:
        return s->tscmode;
    case REG_ADRESULT_1:
        return s->adresult & 0xff;
    case REG_ADRESULT_2:
        return (s->adresult >> 8) & 0x3;
    default:
        return 0;
    }
}

static void tps6507x_adc_write_reg(TPS6507xADCState *s, uint8_t reg, uint8_t data)
{
    switch (reg) {
    case REG_ADCONFIG:
        s->adconfig = data & ~(ADCONFIG_CONV_START | ADCONFIG_EOC);
        if (data & ADCONFIG_CONV_START) {
            /* Real chip: conversion takes ~19us then CONVERSION START
             * self-clears and END OF CONVERSION sets. This model has
             * no reason to delay that -- same reasoning as tsc2007.c's
             * immediate-conversion choice. */
            s->adresult = tps6507x_adc_sample(data & ADCONFIG_INPUT_SELECT);
            s->adconfig |= ADCONFIG_EOC;
        }
        break;
    case REG_TSCMODE:
        s->tscmode = data & 0x07;
        break;
    default:
        /* ADRESULT_1/2 are read-only on the real chip; other
         * registers aren't modeled (see file header). */
        break;
    }
}

static int tps6507x_adc_event(I2CSlave *i2c, enum i2c_event event)
{
    TPS6507xADCState *s = TPS6507X_ADC(i2c);

    switch (event) {
    case I2C_START_SEND:
        s->reg_addr = -1;
        break;
    case I2C_START_RECV:
        /* Repeated-start read reuses the register address latched by
         * the send phase of this same transaction (SS_TSI's combined
         * send-1-byte-then-recv-1-byte devctl pattern). */
        break;
    case I2C_FINISH:
    case I2C_NACK:
        break;
    default:
        return -1;
    }
    return 0;
}

static int tps6507x_adc_send(I2CSlave *i2c, uint8_t data)
{
    TPS6507xADCState *s = TPS6507X_ADC(i2c);

    if (s->reg_addr < 0) {
        s->reg_addr = data;
    } else {
        tps6507x_adc_write_reg(s, s->reg_addr, data);
    }
    return 0;
}

static uint8_t tps6507x_adc_recv(I2CSlave *i2c)
{
    TPS6507xADCState *s = TPS6507X_ADC(i2c);

    if (s->reg_addr < 0) {
        return 0;
    }
    return tps6507x_adc_read_reg(s, s->reg_addr);
}

static void tps6507x_adc_realize(DeviceState *dev, Error **errp)
{
    TPS6507xADCState *s = TPS6507X_ADC(dev);

    /* ADCONFIG default per datasheet Table 10.6.7: END OF CONVERSION
     * bit defaults to 1 (no conversion pending), everything else 0. */
    s->adconfig = ADCONFIG_EOC;
    s->tscmode = 0x07; /* default: TSC and ADC disabled */
    s->adresult = 0;
    s->reg_addr = -1;
}

static void tps6507x_adc_class_init(ObjectClass *oc, const void *data)
{
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(oc);
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = tps6507x_adc_realize;
    sc->event = tps6507x_adc_event;
    sc->send = tps6507x_adc_send;
    sc->recv = tps6507x_adc_recv;
}

static const TypeInfo tps6507x_adc_info = {
    .name = TYPE_TPS6507X_ADC,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(TPS6507xADCState),
    .class_init = tps6507x_adc_class_init,
};

static void tps6507x_adc_register_types(void)
{
    type_register_static(&tps6507x_adc_info);
}

type_init(tps6507x_adc_register_types)
