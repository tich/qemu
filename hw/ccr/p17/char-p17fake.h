/*
 * Minimal behavioral stand-in for whatever is really on the other end
 * of SS_TSI's UART4 serial protocol -- despite the name, likely a
 * display/touch controller, not the V850 "CNR" microcontroller. See
 * hw/ccr/p17/char-p17fake.c's header comment and
 * investigations/qnx-panasonic-emulation/LOG.md's "Correction: not the
 * V850 at all" entry (2026-12-05) for why, and the other LOG.md entries
 * it references for the rest of the reverse-engineering this is based
 * on.
 */
#ifndef CHARDEV_P17FAKE_H
#define CHARDEV_P17FAKE_H

#include "chardev/char.h"
#include "qemu/typedefs.h"

#define TYPE_CHARDEV_P17FAKE "chardev-p17fake"

/*
 * Create a new instance, not registered on the command line (there is no
 * "-chardev p17fake,..." -- this is only ever meant to be wired up
 * internally by a board file, in place of a real -serial chardev).
 */
Chardev *p17fake_chr_new(const char *label);

/*
 * Returns a qemu_irq a board file can connect a GPIO output line to
 * (via qdev_connect_gpio_out()) to model that GPIO resetting this
 * device, as the real P17 module's reset line does. See the
 * implementation's comment in char-p17fake.c for which GPIO that is
 * on this board and how it was found.
 */
qemu_irq p17fake_chr_get_reset_irq(Chardev *chr);

/*
 * Returns a qemu_irq for the display link's own wake/sleep GPIO
 * ("CAN wakeup" in SS_TSI's own naming) -- see p17fake_link_in()'s
 * comment in char-p17fake.c for which GPIO that is and what level
 * means what.
 */
qemu_irq p17fake_chr_get_link_irq(Chardev *chr);

/*
 * Pushes the current touch state (from a board-level input device --
 * see ccr.c) into this chardev, to report in the next 0x10 reply. x/y
 * are 0-255, already scaled to whatever range p17fake_build_reply10()'s
 * comment in char-p17fake.c documents.
 */
void p17fake_chr_touch_event(Chardev *chr, bool down, uint8_t x, uint8_t y);

#endif
