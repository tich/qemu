/*
 * TI TWL4030 (Triton 2) PMIC/audio/keypad companion chip emulation.
 *
 * Ported from the qemu-linaro 2014.01 release (Linaro-only, never
 * upstreamed to mainline QEMU) for the GM "CCR" MyLink board support
 * -- see hw/arm/ccr.c and hw/misc/twl4030.c.
 */

#ifndef HW_MISC_TWL4030_H
#define HW_MISC_TWL4030_H

#include "hw/i2c/i2c.h"
#include "hw/core/irq.h"

typedef struct {
    int code;
    int column;
    int row;
} TWL4030KeyMap;

typedef enum twl4030_adc_type {
    TWL4030_ADC_RT,
    TWL4030_ADC_GP,
    TWL4030_ADC_BCI
} twl4030_adc_type;

typedef uint16_t (*twl4030_madc_callback)(twl4030_adc_type type, int ch);

void *twl4030_init(I2CBus *bus, qemu_irq irq1, qemu_irq irq2,
                   const TWL4030KeyMap *keymap);
void *twl5031_init(I2CBus *bus, qemu_irq irq1, qemu_irq irq2,
                   const TWL4030KeyMap *keymap);
void twl4030_set_powerbutton_state(void *opaque, int pressed);
void twl4030_madc_attach(void *opaque, twl4030_madc_callback cb);

#endif
