/*
 * Behavioral stand-in for the real V850 "CNR" microcontroller, on the
 * other end of SS_SCM_IPC's SPI link -- unlike hw/ccr/p17/char-p17fake.c's
 * UART4 peer, which turned out NOT to be the V850 (see that file's
 * header comment), this one really is. Implements the real link-layer
 * framing/state machine (sequence numbers, checksums, handshake) the
 * user reverse-engineered from the real V850 firmware; the message
 * layer riding on top of it is still unknown and not modeled. See
 * hw/ccr/v850/v850fake.c's header comment for the full writeup.
 */
#ifndef HW_MISC_V850FAKE_H
#define HW_MISC_V850FAKE_H

#include "qemu/typedefs.h"

#define TYPE_V850FAKE "v850fake"

/*
 * Create a new instance, not registered on the command line -- like
 * chardev-p17fake, this is only ever meant to be wired up internally
 * by a board file. Returns a realized DeviceState with two named GPIO
 * outputs ("srdy", "sreq", 1 line each -- connect with
 * qdev_connect_gpio_out_named()) and v850fake_txrx() below as its SPI
 * peer callback (attach with omap_mcspi_attach()). See ccr.c for how
 * all three get wired to the real GPIO/SPI lines this was found on.
 */
DeviceState *v850fake_create(void);

/*
 * The SPI peer callback itself -- matches omap_mcspi.c's per-channel
 * `uint32_t (*txrx)(void *opaque, uint32_t, int)` member exactly.
 * `opaque` must be the DeviceState this device's v850fake_create()
 * returned. See v850fake.c's comment on the function body for what it
 * does and doesn't do with the value.
 */
uint32_t v850fake_txrx(void *opaque, uint32_t val, int bits);

/* Hooks the "v850in" chardev (if present) up to the key/knob injector (v850fake_input.c). */
void v850fake_input_attach(DeviceState *dev);

/* Same as the socket's `key NAME down|up` / `knob NAME +N|-N`, callable in-process (returns the
 * reply text, "ok ..." or "err ..."). Only valid after v850fake_create(). */
const char *v850fake_ui_key(const char *name, bool down);
const char *v850fake_ui_knob(const char *name, int steps);

const char *v850fake_raw_frame(uint8_t src, uint8_t dst, uint8_t op, const uint8_t *d, uint8_t len);

#endif
