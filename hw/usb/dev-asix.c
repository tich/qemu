/*
 * ASIX AX88772 USB 2.0 Fast Ethernet adapter ("usb-asix").
 *
 * Written for the CCR head unit (hw/arm/ccr.c), whose firmware ships exactly
 * one NIC driver: the io-net "devn-asix.so" (loaded into io-pkt through
 * devnp-shim.so). This models what that driver binary actually uses, read
 * from its decompile (emulation_QNX LOG (135)), so the unmodified driver binds
 * it as an ordinary AX88772 dongle:
 *
 * - Identity: the driver's own table matches VID/PID only (no class check);
 *   0b95:7720 = "AX88772" (chip 0x88772). Vendor class 0xff.
 * - One interface, four pipes, all required (ax_parse_descriptors wants
 *   control + bulk IN + bulk OUT + interrupt IN, else it refuses the device):
 *   EP1 interrupt IN (8 B), EP2 bulk IN, EP3 bulk OUT.
 * - Vendor requests (bmRequestType 0xc0 / 0x40), AX88772 numbering:
 *   06 SW_MII, 07 READ_MII (value = PHY addr, index = reg), 08 WRITE_MII,
 *   0a HW_MII, 0b READ_EEPROM, 0f/10 READ/WRITE_RX_CTL, 11/12 IPG,
 *   13/14 READ/WRITE_NODE_ID, 16 WRITE_MULTI_FILTER, 19 READ_PHY_ID
 *   (byte 1 = PHY address, read by ax_configuration), 1a/1b medium status /
 *   mode, 1e/1f GPIOs, 20 SW_RESET, 21 SW_PHY_STATUS, 22 SW_PHY_SELECT.
 *   Unknown ones are accepted (OUT) or read as zeros (IN) and logged.
 * - The link is read through the driver's MDI library (clause-22 MII over the
 *   vendor requests): a PHY at address 0x10 with the AX88772's internal PHY
 *   ID (003b:1881), link up, autonegotiation complete, partner 100BASE-TX FD.
 *   BMCR reset and AN-restart bits self-clear.
 * - Framing (AX88772, not 88172): every bulk-OUT transfer is one frame with a
 *   4-byte header {len16, ~len16}; every bulk-IN transfer carries frames, each
 *   with the same header and padded to an even length (the driver skips the
 *   pad byte). We put one frame per IN transfer, ending in a short packet (a
 *   zero-length packet when the transfer is an exact multiple of maxpacket).
 * - RX_CTL filter: nothing is delivered until SO (bit 7) is set; PRO (bit 0)
 *   = everything, AMALL (bit 1) / AM (bit 4) = multicast, AB (bit 3) =
 *   broadcast, else unicast to the node ID only.
 * - The interrupt endpoint NAKs: the driver ignores its content (ax_int_cbf
 *   only re-arms it) and learns link state from MII polling.
 *
 * Backend: any QEMU -netdev (ccrvm uses "-netdev user", SLIRP).
 * Tracing: CCR_ASIX_TRACE=1 logs vendor requests and frames to stderr;
 * the bind/reset lines are always logged.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/usb/usb.h"
#include "migration/vmstate.h"
#include "desc.h"
#include "net/net.h"
#include "net/eth.h"
#include "qemu/module.h"
#include "qom/object.h"

#define TYPE_USB_ASIX "usb-asix"
OBJECT_DECLARE_SIMPLE_TYPE(USBAsixState, USB_ASIX)

#define ASIX_PHY_ADDR   0x10
#define ASIX_RXQ        16          /* frames buffered toward the guest */
#define ASIX_FRAME_MAX  1518
#define ASIX_BUF        (ASIX_FRAME_MAX + 4 + 1)

#define EP_INTR   1
#define EP_BULKIN 2
#define EP_BULKOUT 3

#define RXCTL_PRO   0x0001
#define RXCTL_AMALL 0x0002
#define RXCTL_AB    0x0008
#define RXCTL_AM    0x0010
#define RXCTL_SO    0x0080

enum {
    STR_MANUFACTURER = 1,
    STR_PRODUCT,
    STR_SERIALNUMBER,
};

static const USBDescStrings asix_strings = {
    [STR_MANUFACTURER] = "ASIX Elec. Corp.",
    [STR_PRODUCT]      = "AX88772",
    [STR_SERIALNUMBER] = "000001",
};

#define ASIX_EPS(bulk_maxp, intr_ival)                                      \
    (USBDescEndpoint[]) {                                                   \
        { .bEndpointAddress = USB_DIR_IN | EP_INTR,                         \
          .bmAttributes = USB_ENDPOINT_XFER_INT,                            \
          .wMaxPacketSize = 8, .bInterval = (intr_ival) },                  \
        { .bEndpointAddress = USB_DIR_IN | EP_BULKIN,                       \
          .bmAttributes = USB_ENDPOINT_XFER_BULK,                           \
          .wMaxPacketSize = (bulk_maxp) },                                  \
        { .bEndpointAddress = USB_DIR_OUT | EP_BULKOUT,                     \
          .bmAttributes = USB_ENDPOINT_XFER_BULK,                           \
          .wMaxPacketSize = (bulk_maxp) },                                  \
    }

static const USBDescIface asix_iface_full = {
    .bInterfaceNumber   = 0,
    .bNumEndpoints      = 3,
    .bInterfaceClass    = USB_CLASS_VENDOR_SPEC,
    .bInterfaceSubClass = 0xff,
    .bInterfaceProtocol = 0x00,
    .eps = ASIX_EPS(64, 100),           /* full speed: 100 frames = 100 ms */
};

static const USBDescIface asix_iface_high = {
    .bInterfaceNumber   = 0,
    .bNumEndpoints      = 3,
    .bInterfaceClass    = USB_CLASS_VENDOR_SPEC,
    .bInterfaceSubClass = 0xff,
    .bInterfaceProtocol = 0x00,
    .eps = ASIX_EPS(512, 11),           /* high speed: 2^10 uframes = 128 ms */
};

#define ASIX_DEVICE(iface)                                                  \
    {                                                                       \
        .bcdUSB = 0x0200, .bDeviceClass = USB_CLASS_VENDOR_SPEC,            \
        .bDeviceSubClass = 0xff, .bMaxPacketSize0 = 64,                     \
        .bNumConfigurations = 1,                                            \
        .confs = (USBDescConfig[]) { {                                      \
            .bNumInterfaces = 1, .bConfigurationValue = 1,                  \
            .bmAttributes = USB_CFG_ATT_ONE, .bMaxPower = 125,              \
            .nif = 1, .ifs = &(iface),                                      \
        } },                                                                \
    }

static const USBDescDevice asix_dev_full = ASIX_DEVICE(asix_iface_full);
static const USBDescDevice asix_dev_high = ASIX_DEVICE(asix_iface_high);

static const USBDesc asix_desc = {
    .id = {
        .idVendor      = 0x0b95,
        .idProduct     = 0x7720,
        .bcdDevice     = 0x0001,
        .iManufacturer = STR_MANUFACTURER,
        .iProduct      = STR_PRODUCT,
        .iSerialNumber = STR_SERIALNUMBER,
    },
    .full = &asix_dev_full,
    .high = &asix_dev_high,
    .str  = asix_strings,
};

typedef struct AsixFrame {
    uint16_t len;                       /* header + frame + pad */
    uint8_t data[ASIX_BUF];
} AsixFrame;

struct USBAsixState {
    USBDevice dev;
    NICConf conf;
    NICState *nic;

    uint8_t node_id[6];
    uint16_t rx_ctl;
    uint16_t medium_mode;
    uint8_t ipg[3];
    uint8_t gpio;
    uint8_t sw_reset;
    uint8_t phy_select;
    uint8_t mcast[8];
    uint16_t mii[32];

    /* guest-bound frames: ring; rx_pos = bytes of rxq[rx_head] already sent */
    AsixFrame rxq[ASIX_RXQ];
    int rx_head, rx_count;
    uint32_t rx_pos;
    bool rx_zlp;                        /* owe a ZLP after an exact multiple */

    /* host-bound: the frame being assembled from OUT packets */
    uint8_t tx_buf[ASIX_BUF + 512];
    uint32_t tx_len;

    bool trace;
    uint64_t n_rx, n_tx, n_rx_drop;
};

#define ATRACE(s, fmt, ...) do {                                            \
        if ((s)->trace) {                                                   \
            fprintf(stderr, "asix: " fmt "\n", ## __VA_ARGS__);              \
        }                                                                   \
    } while (0)

static void asix_mii_reset(USBAsixState *s)
{
    memset(s->mii, 0, sizeof(s->mii));
    s->mii[0] = 0x3100;                 /* BMCR: 100M, AN enable, FD */
    s->mii[1] = 0x786d;                 /* BMSR: caps, AN complete, link up */
    s->mii[2] = 0x003b;                 /* PHYID1: AX88772 internal PHY */
    s->mii[3] = 0x1881;                 /* PHYID2 */
    s->mii[4] = 0x05e1;                 /* ANAR: pause, 100FD/HD, 10FD/HD */
    s->mii[5] = 0x45e1;                 /* ANLPAR: ACK + same abilities */
    s->mii[6] = 0x0001;                 /* ANER: partner AN able */
}

static uint16_t asix_mii_read(USBAsixState *s, int phy, int reg)
{
    if (phy != ASIX_PHY_ADDR || reg < 0 || reg >= 32) {
        return 0xffff;                  /* nothing on the bus there */
    }
    return s->mii[reg];
}

static void asix_mii_write(USBAsixState *s, int phy, int reg, uint16_t v)
{
    if (phy != ASIX_PHY_ADDR || reg < 0 || reg >= 32) {
        return;
    }
    switch (reg) {
    case 0:
        if (v & 0x8000) {               /* reset: self-clearing, regs default */
            uint16_t anar = s->mii[4];
            asix_mii_reset(s);
            s->mii[4] = anar;
            return;
        }
        s->mii[0] = v & ~0x0200;        /* restart AN completes at once */
        break;
    case 1: case 2: case 3: case 5: case 6:
        break;                          /* read-only */
    default:
        s->mii[reg] = v;
    }
}

static void asix_rx_flush(USBAsixState *s)
{
    s->rx_head = s->rx_count = 0;
    s->rx_pos = 0;
    s->rx_zlp = false;
}

static void asix_handle_reset(USBDevice *dev)
{
    USBAsixState *s = USB_ASIX(dev);

    s->rx_ctl = 0;
    s->medium_mode = 0;
    s->tx_len = 0;
    asix_rx_flush(s);
    asix_mii_reset(s);
    memcpy(s->node_id, s->conf.macaddr.a, 6);
    fprintf(stderr, "asix: reset (MAC %02x:%02x:%02x:%02x:%02x:%02x)\n",
            s->node_id[0], s->node_id[1], s->node_id[2],
            s->node_id[3], s->node_id[4], s->node_id[5]);
}

#define VENDOR_IN  ((USB_DIR_IN | USB_TYPE_VENDOR | USB_RECIP_DEVICE) << 8)
#define VENDOR_OUT ((USB_DIR_OUT | USB_TYPE_VENDOR | USB_RECIP_DEVICE) << 8)

static void asix_handle_control(USBDevice *dev, USBPacket *p, int request,
                                int value, int index, int length,
                                uint8_t *data)
{
    USBAsixState *s = USB_ASIX(dev);
    int ret = usb_desc_handle_control(dev, p, request, value, index, length,
                                      data);
    if (ret >= 0) {
        return;
    }

    int req = request & 0xff;
    bool in = (request & 0xff00) == VENDOR_IN;
    if (!in && (request & 0xff00) != VENDOR_OUT) {
        p->status = USB_RET_STALL;
        return;
    }

    int n = 0;                          /* IN reply length */
    if (in) {
        memset(data, 0, length);
    }
    switch (req) {
    case 0x06: case 0x0a:               /* SW_MII / HW_MII ownership */
        break;
    case 0x07:                          /* READ_MII */
        if (in) {
            stw_le_p(data, asix_mii_read(s, value, index));
            n = 2;
        }
        break;
    case 0x08:                          /* WRITE_MII */
        if (length >= 2) {
            asix_mii_write(s, value, index, lduw_le_p(data));
        }
        break;
    case 0x0b:                          /* READ_EEPROM: blank */
        n = 2;
        break;
    case 0x0f:                          /* READ_RX_CTL */
        stw_le_p(data, s->rx_ctl);
        n = 2;
        break;
    case 0x10: {                        /* WRITE_RX_CTL */
        uint16_t old = s->rx_ctl;
        s->rx_ctl = value;
        if (!(value & RXCTL_SO)) {
            asix_rx_flush(s);
        }
        if (old != value) {
            fprintf(stderr, "asix: RX_CTL 0x%04x\n", value);
        }
        if (value & RXCTL_SO) {
            qemu_flush_queued_packets(qemu_get_queue(s->nic));
        }
        break;
    }
    case 0x11:                          /* READ_IPG */
        memcpy(data, s->ipg, 3);
        n = 3;
        break;
    case 0x12:                          /* WRITE_IPG */
        s->ipg[0] = value;
        s->ipg[1] = value >> 8;
        s->ipg[2] = index;
        break;
    case 0x13:                          /* READ_NODE_ID */
        memcpy(data, s->node_id, 6);
        n = 6;
        break;
    case 0x14:                          /* WRITE_NODE_ID */
        if (length >= 6) {
            memcpy(s->node_id, data, 6);
        }
        break;
    case 0x15:                          /* READ_MULTI_FILTER */
        memcpy(data, s->mcast, 8);
        n = 8;
        break;
    case 0x16:                          /* WRITE_MULTI_FILTER */
        memcpy(s->mcast, data, MIN(length, 8));
        break;
    case 0x19:                          /* READ_PHY_ID: [0] 2nd, [1] primary */
        data[0] = 0xe0;
        data[1] = ASIX_PHY_ADDR;
        n = 2;
        break;
    case 0x1a:                          /* READ_MEDIUM_STATUS */
        stw_le_p(data, s->medium_mode);
        n = 2;
        break;
    case 0x1b:                          /* WRITE_MEDIUM_MODE */
        if (s->medium_mode != value) {
            fprintf(stderr, "asix: medium mode 0x%04x\n", value);
        }
        s->medium_mode = value;
        break;
    case 0x1e:                          /* READ_GPIOS */
        data[0] = s->gpio;
        n = 1;
        break;
    case 0x1f:                          /* WRITE_GPIOS */
        s->gpio = value;
        break;
    case 0x20:                          /* SW_RESET */
        s->sw_reset = value;
        break;
    case 0x21:                          /* SW_PHY_STATUS */
        data[0] = s->phy_select;
        n = 1;
        break;
    case 0x22:                          /* SW_PHY_SELECT */
        s->phy_select = value;
        break;
    default:
        fprintf(stderr, "asix: unknown vendor %s req 0x%02x value 0x%04x "
                "index 0x%04x len %d\n", in ? "IN" : "OUT", req, value, index,
                length);
        n = in ? length : 0;
    }
    ATRACE(s, "vendor %s 0x%02x value 0x%04x index 0x%04x len %d",
           in ? "IN" : "OUT", req, value, index, length);
    if (in) {
        p->actual_length = MIN(n, length);
    }
}

static bool asix_rx_accept(USBAsixState *s, const uint8_t *buf, size_t size)
{
    if (!(s->rx_ctl & RXCTL_SO) || size < 14) {
        return false;
    }
    if (s->rx_ctl & RXCTL_PRO) {
        return true;
    }
    if (is_broadcast_ether_addr(buf)) {
        return s->rx_ctl & RXCTL_AB;
    }
    if (is_multicast_ether_addr(buf)) {
        return s->rx_ctl & (RXCTL_AMALL | RXCTL_AM);
    }
    return !memcmp(buf, s->node_id, 6);
}

static bool asix_can_receive(NetClientState *nc)
{
    USBAsixState *s = qemu_get_nic_opaque(nc);

    return s->dev.config && (s->rx_ctl & RXCTL_SO) && s->rx_count < ASIX_RXQ;
}

static ssize_t asix_receive(NetClientState *nc, const uint8_t *buf,
                            size_t size)
{
    USBAsixState *s = qemu_get_nic_opaque(nc);

    if (!s->dev.config || !(s->rx_ctl & RXCTL_SO)) {
        return size;                    /* link "down" to the host: drop */
    }
    if (size > ASIX_FRAME_MAX || !asix_rx_accept(s, buf, size)) {
        s->n_rx_drop++;
        return size;
    }
    if (s->rx_count >= ASIX_RXQ) {
        return 0;                       /* queued by the net layer; flushed */
    }
    AsixFrame *f = &s->rxq[(s->rx_head + s->rx_count) % ASIX_RXQ];
    stw_le_p(f->data, size);
    stw_le_p(f->data + 2, ~size & 0xffff);
    memcpy(f->data + 4, buf, size);
    f->len = 4 + size;
    if (size & 1) {
        f->data[f->len++] = 0;          /* even padding */
    }
    s->rx_count++;
    s->n_rx++;
    ATRACE(s, "host->guest frame %zu B (queued %d)", size, s->rx_count);
    return size;
}

static void asix_bulk_in(USBAsixState *s, USBPacket *p)
{
    if (s->rx_zlp) {                    /* end the previous transfer */
        s->rx_zlp = false;
        return;                         /* actual_length 0 */
    }
    if (!s->rx_count) {
        p->status = USB_RET_NAK;
        return;
    }
    AsixFrame *f = &s->rxq[s->rx_head];
    uint32_t left = f->len - s->rx_pos;
    uint32_t n = MIN(left, (uint32_t)p->iov.size);
    uint32_t maxp = p->ep->max_packet_size;

    usb_packet_copy(p, f->data + s->rx_pos, n);
    s->rx_pos += n;
    if (s->rx_pos >= f->len) {
        /* Done; a transfer ending on a full packet needs a ZLP after it. */
        s->rx_zlp = maxp && !(n % maxp) && n == p->iov.size;
        s->rx_pos = 0;
        s->rx_head = (s->rx_head + 1) % ASIX_RXQ;
        s->rx_count--;
        qemu_flush_queued_packets(qemu_get_queue(s->nic));
    }
}

static void asix_bulk_out(USBAsixState *s, USBPacket *p)
{
    size_t n = p->iov.size;

    if (s->tx_len + n > sizeof(s->tx_buf)) {
        fprintf(stderr, "asix: TX overrun (%u + %zu), frame dropped\n",
                s->tx_len, n);
        s->tx_len = 0;
        usb_packet_skip(p, n);
        return;
    }
    usb_packet_copy(p, s->tx_buf + s->tx_len, n);
    s->tx_len += n;

    while (s->tx_len >= 4) {
        uint16_t len = lduw_le_p(s->tx_buf);
        uint16_t chk = lduw_le_p(s->tx_buf + 2);
        if ((uint16_t)~chk != len || len > ASIX_FRAME_MAX + 4) {
            fprintf(stderr, "asix: bad TX header %04x/%04x, resync\n",
                    len, chk);
            s->tx_len = 0;
            return;
        }
        if (s->tx_len < 4u + len) {
            return;                     /* more packets to come */
        }
        ATRACE(s, "guest->host frame %u B", len);
        s->n_tx++;
        qemu_send_packet(qemu_get_queue(s->nic), s->tx_buf + 4, len);
        /* One frame per transfer: anything past it is padding. */
        s->tx_len = 0;
    }
}

static void asix_handle_data(USBDevice *dev, USBPacket *p)
{
    USBAsixState *s = USB_ASIX(dev);

    switch (p->pid) {
    case USB_TOKEN_IN:
        if (p->ep->nr == EP_BULKIN) {
            asix_bulk_in(s, p);
        } else {
            p->status = USB_RET_NAK;    /* interrupt EP: see header */
        }
        break;
    case USB_TOKEN_OUT:
        if (p->ep->nr == EP_BULKOUT) {
            asix_bulk_out(s, p);
        } else {
            p->status = USB_RET_STALL;
        }
        break;
    default:
        p->status = USB_RET_STALL;
    }
}

static void asix_cleanup(NetClientState *nc)
{
    USBAsixState *s = qemu_get_nic_opaque(nc);

    s->nic = NULL;
}

static NetClientInfo asix_net_info = {
    .type = NET_CLIENT_DRIVER_NIC,
    .size = sizeof(NICState),
    .can_receive = asix_can_receive,
    .receive = asix_receive,
    .cleanup = asix_cleanup,
};

static void asix_realize(USBDevice *dev, Error **errp)
{
    USBAsixState *s = USB_ASIX(dev);
    const char *t = getenv("CCR_ASIX_TRACE");

    s->trace = t && *t && *t != '0';
    usb_desc_create_serial(dev);
    usb_desc_init(dev);
    qemu_macaddr_default_if_unset(&s->conf.macaddr);
    s->nic = qemu_new_nic(&asix_net_info, &s->conf,
                          object_get_typename(OBJECT(s)), dev->qdev.id,
                          &dev->qdev.mem_reentrancy_guard, s);
    qemu_format_nic_info_str(qemu_get_queue(s->nic), s->conf.macaddr.a);
    asix_handle_reset(dev);
}

static void asix_unrealize(USBDevice *dev)
{
    USBAsixState *s = USB_ASIX(dev);

    fprintf(stderr, "asix: unplugged (frames to guest %" PRIu64
            ", from guest %" PRIu64 ", filtered %" PRIu64 ")\n",
            s->n_rx, s->n_tx, s->n_rx_drop);
    qemu_del_nic(s->nic);
}

static const VMStateDescription vmstate_usb_asix = {
    .name = TYPE_USB_ASIX,
    .unmigratable = 1,
};

static const Property asix_properties[] = {
    DEFINE_NIC_PROPERTIES(USBAsixState, conf),
};

static void asix_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    USBDeviceClass *uc = USB_DEVICE_CLASS(klass);

    uc->realize        = asix_realize;
    uc->unrealize      = asix_unrealize;
    uc->product_desc   = "ASIX AX88772";
    uc->usb_desc       = &asix_desc;
    uc->handle_reset   = asix_handle_reset;
    uc->handle_control = asix_handle_control;
    uc->handle_data    = asix_handle_data;
    set_bit(DEVICE_CATEGORY_NETWORK, dc->categories);
    dc->desc = "ASIX AX88772 USB Ethernet adapter";
    dc->vmsd = &vmstate_usb_asix;
    device_class_set_props(dc, asix_properties);
}

static const TypeInfo asix_info = {
    .name          = TYPE_USB_ASIX,
    .parent        = TYPE_USB_DEVICE,
    .instance_size = sizeof(USBAsixState),
    .class_init    = asix_class_init,
};

static void asix_register_types(void)
{
    type_register_static(&asix_info);
}

type_init(asix_register_types)
