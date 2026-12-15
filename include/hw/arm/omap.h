/*
 * Texas Instruments OMAP processors.
 *
 * Copyright (C) 2006-2008 Andrzej Zaborowski  <balrog@zabor.org>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 or
 * (at your option) version 3 of the License.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, see <http://www.gnu.org/licenses/>.
 */

#ifndef HW_ARM_OMAP_H
#define HW_ARM_OMAP_H

#include "system/memory.h"
#include "target/arm/cpu-qom.h"
#include "qemu/log.h"
#include "qom/object.h"

#define OMAP_EMIFS_BASE    0x00000000
#define OMAP_CS0_BASE      0x00000000
#define OMAP_CS1_BASE      0x04000000
#define OMAP_CS2_BASE      0x08000000
#define OMAP_CS3_BASE      0x0c000000
#define OMAP_EMIFF_BASE    0x10000000
#define OMAP_IMIF_BASE     0x20000000
#define OMAP_LOCALBUS_BASE 0x30000000
#define OMAP_MPUI_BASE     0xe1000000

/* OMAP3-specific (ported for GM "CCR" MyLink board support, see hw/arm/ccr.c) */
#define OMAP3_Q1_BASE       0x40000000
#define OMAP3_L4_BASE       0x48000000
#define OMAP3_SRAM_BASE     0x40200000
#define OMAP3_L3_BASE       0x68000000
#define OMAP3_Q2_BASE       0x80000000
#define OMAP3_Q3_BASE       0xc0000000
#define OMAP3XXX_SRAM_SIZE     0x00010000
#define OMAP3XXX_BOOTROM_SIZE  0x00008000

#define OMAP15XX_SRAM_SIZE 0x00030000
#define OMAP_CS0_SIZE      0x04000000
#define OMAP_CS1_SIZE      0x04000000
#define OMAP_CS2_SIZE      0x04000000
#define OMAP_CS3_SIZE      0x04000000

/* omap_clk.c */
struct omap_mpu_state_s;
typedef struct clk *omap_clk;
omap_clk omap_findclk(struct omap_mpu_state_s *mpu, const char *name);
void omap_clk_init(struct omap_mpu_state_s *mpu);
void omap_clk_adduser(struct clk *clk, qemu_irq user);
void omap_clk_get(omap_clk clk);
void omap_clk_put(omap_clk clk);
void omap_clk_onoff(omap_clk clk, int on);
void omap_clk_canidle(omap_clk clk, int can);
void omap_clk_setrate(omap_clk clk, int divide, int multiply);
int64_t omap_clk_getrate(omap_clk clk);
void omap_clk_reparent(omap_clk clk, omap_clk parent);

/* omap_intc.c */
#define TYPE_OMAP_INTC "omap-intc"
typedef struct OMAPIntcState OMAPIntcState;
DECLARE_INSTANCE_CHECKER(OMAPIntcState, OMAP_INTC, TYPE_OMAP_INTC)


/*
 * TODO: Ideally we should have a clock framework that
 * let us wire these clocks up with QOM properties or links.
 *
 * qdev should support a generic means of defining a 'port' with
 * an arbitrary interface for connecting two devices. Then we
 * could reframe the omap clock API in terms of clock ports,
 * and get some type safety. For now the best qdev provides is
 * passing an arbitrary pointer.
 * (It's not possible to pass in the string which is the clock
 * name, because this device does not have the necessary information
 * (ie the struct omap_mpu_state_s*) to do the clockname to pointer
 * translation.)
 */
void omap_intc_set_iclk(OMAPIntcState *intc, omap_clk clk);
void omap_intc_set_fclk(OMAPIntcState *intc, omap_clk clk);

/* omap_i2c.c */
#define TYPE_OMAP_I2C "omap_i2c"
OBJECT_DECLARE_SIMPLE_TYPE(OMAPI2CState, OMAP_I2C)


/* TODO: clock framework (see above) */
void omap_i2c_set_iclk(OMAPI2CState *i2c, omap_clk clk);
void omap_i2c_set_fclk(OMAPI2CState *i2c, omap_clk clk);

/* omap_gpio.c */
#define TYPE_OMAP1_GPIO "omap-gpio"
typedef struct Omap1GpioState Omap1GpioState;
DECLARE_INSTANCE_CHECKER(Omap1GpioState, OMAP1_GPIO,
                         TYPE_OMAP1_GPIO)

/* TODO: clock framework (see above) */
void omap_gpio_set_clk(Omap1GpioState *gpio, omap_clk clk);

#define TYPE_OMAP2_GPIO "omap2-gpio"
typedef struct Omap2GpioState Omap2GpioState;
DECLARE_INSTANCE_CHECKER(Omap2GpioState, OMAP2_GPIO,
                         TYPE_OMAP2_GPIO)

/* omap_spi.c */
#define TYPE_OMAP_MCSPI "omap-mcspi"

/* hw/display/omap_dss.c */
#define TYPE_OMAP_DSS "omap-dss"

/* hw/misc/omap3_sgx.c */
#define TYPE_OMAP3_SGX "omap3-sgx"

/* hw/misc/omap3_mcbsp.c */
#define TYPE_OMAP3_MCBSP "omap3-mcbsp"

/* hw/misc/omap3_usbotg.c */
#define TYPE_OMAP3_USBOTG "omap3-usbotg"

/* hw/misc/omap3_vpfe.c */
#define TYPE_OMAP3_VPFE "omap3-vpfe"

/* mpu_model must be set before realize; it picks the module count (4 for
 * omap2420, 5 for omap2430, 6 for omap3430 and later) and bank revision. */
void omap2_gpio_set_mpu_model(Omap2GpioState *gpio, int mpu_model);
/* TODO: clock framework (see above) */
void omap2_gpio_set_iclk(Omap2GpioState *gpio, omap_clk clk);
void omap2_gpio_set_fclk(Omap2GpioState *gpio, int i, omap_clk clk);

/*
 * Common IRQ numbers for level 1 interrupt handler
 * See /usr/include/asm-arm/arch-omap/irqs.h in Linux.
 */
#define OMAP_INT_CAMERA            1
#define OMAP_INT_FIQ               3
#define OMAP_INT_RTDX              6
#define OMAP_INT_DSP_MMU_ABORT     7
#define OMAP_INT_HOST              8
#define OMAP_INT_ABORT             9
#define OMAP_INT_BRIDGE_PRIV       13
#define OMAP_INT_GPIO_BANK1        14
#define OMAP_INT_UART3             15
#define OMAP_INT_TIMER3            16
#define OMAP_INT_DMA_CH0_6         19
#define OMAP_INT_DMA_CH1_7         20
#define OMAP_INT_DMA_CH2_8         21
#define OMAP_INT_DMA_CH3           22
#define OMAP_INT_DMA_CH4           23
#define OMAP_INT_DMA_CH5           24
#define OMAP_INT_DMA_LCD           25
#define OMAP_INT_TIMER1            26
#define OMAP_INT_WD_TIMER          27
#define OMAP_INT_BRIDGE_PUB        28
#define OMAP_INT_TIMER2            30
#define OMAP_INT_LCD_CTRL          31

/*
 * Common OMAP-15xx IRQ numbers for level 1 interrupt handler
 */
#define OMAP_INT_15XX_IH2_IRQ      0

/*
 * OMAP-310 specific IRQ numbers for level 1 interrupt handler
 */
#define OMAP_INT_310_McBSP2_TX     4
#define OMAP_INT_310_McBSP2_RX     5
#define OMAP_INT_310_HSB_MAILBOX1  12
#define OMAP_INT_310_HSAB_MMU      18

/*
 * Common IRQ numbers for level 2 interrupt handler
 */
#define OMAP_INT_KEYBOARD      1
#define OMAP_INT_uWireTX       2
#define OMAP_INT_uWireRX       3
#define OMAP_INT_I2C           4
#define OMAP_INT_MPUIO         5
#define OMAP_INT_USB_HHC_1     6
#define OMAP_INT_McBSP3TX      10
#define OMAP_INT_McBSP3RX      11
#define OMAP_INT_McBSP1TX      12
#define OMAP_INT_McBSP1RX      13
#define OMAP_INT_UART1         14
#define OMAP_INT_UART2         15
#define OMAP_INT_USB_W2FC      20
#define OMAP_INT_1WIRE         21
#define OMAP_INT_OS_TIMER      22
#define OMAP_INT_OQN           23
#define OMAP_INT_GAUGE_32K     24
#define OMAP_INT_RTC_TIMER     25
#define OMAP_INT_RTC_ALARM     26
#define OMAP_INT_DSP_MMU       28

/*
 * OMAP-310 specific IRQ numbers for level 2 interrupt handler
 */
#define OMAP_INT_310_FAC               0
#define OMAP_INT_310_USB_HHC_2         7
#define OMAP_INT_310_MCSI1_FE          16
#define OMAP_INT_310_MCSI2_FE          17
#define OMAP_INT_310_USB_W2FC_ISO      29
#define OMAP_INT_310_USB_W2FC_NON_ISO  30
#define OMAP_INT_310_McBSP2RX_OF       31

/* omap_dma.c */
struct soc_dma_s;
struct soc_dma_s *omap_dma_init(hwaddr base, qemu_irq *irqs,
                                MemoryRegion *sysmem,
                                qemu_irq lcd_irq,
                                struct omap_mpu_state_s *mpu, omap_clk clk);
void omap_dma_reset(struct soc_dma_s *s);
void omap3_cpu_set_vbar(struct omap_mpu_state_s *s, uint32_t vbar);
void omap3_cpu_set_mvbar(struct omap_mpu_state_s *s, uint32_t mvbar);

/* omap_dma4.c: real OMAP3 System DMA (SDMA) controller. */
qemu_irq omap3_sdma_drq(DeviceState *dma, int sync);
void omap3_sdma_register_fifo(DeviceState *dma, hwaddr addr,
                              DeviceState *target);
/*
 * Mark DRQ line `sync` as a real level-sensitive request in packet
 * synchronization mode (TRM 9.4.13): one packet per serviced request,
 * the channel keeps servicing for as long as the line stays high (also
 * across frame/link boundaries), and enabling a channel whose line is
 * already high starts it at once. Opt-in per line (hw/misc/omap3_mcbsp.c);
 * MMC/McSPI keep the older pulse-driven behaviour they were tuned against.
 */
void omap3_sdma_set_level_sync(DeviceState *dma, int sync);

/* hw/misc/omap3_mcbsp.c: direct DRR/DXR accessors for omap3_sdma's use,
 * and the board-level wiring a McBSP cannot see in its own registers. */
uint32_t omap3_mcbsp_fifo_read(DeviceState *dev, hwaddr addr);
void omap3_mcbsp_fifo_write(DeviceState *dev, hwaddr addr, uint32_t value);
void omap3_mcbsp_set_board(DeviceState *dev, const char *audiodev,
                           uint32_t clks_hz, uint32_t ext_fs_hz);

/* hw/sd/omap3_mmc.c: direct FIFO accessors for omap3_sdma's use. */
uint32_t omap3_mmc_fifo_read(DeviceState *dev);
void omap3_mmc_fifo_write(DeviceState *dev, uint32_t value);

/*
 * hw/ssi/omap_spi.c: direct FIFO accessors for omap3_sdma's use --
 * unlike MMC's single FIFO register, McSPI has one TX/RX pair per
 * channel, so the (already page-relative-safe) absolute address is
 * passed through so the callee can tell which channel's register is
 * being targeted.
 */
uint32_t omap_mcspi_fifo_read(DeviceState *dev, hwaddr addr);
void omap_mcspi_fifo_write(DeviceState *dev, hwaddr addr, uint32_t value);

/*
 * hw/ssi/omap_spi.c: attach a peer device to one of this McSPI
 * instance's 4 (hardware-permitting) channels, so that channel's
 * transfers actually go somewhere instead of being silent no-ops
 * (omap_mcspi_transfer_run()'s `if (ch->txrx)` guard). `txrx` is
 * called once per word clocked out, exactly like the `(*txrx)`
 * member it sets -- see that struct's comment for the exact
 * semantics. Board code calls this after the TYPE_OMAP_MCSPI device
 * is realized (it only stores the pointers, no QOM machinery
 * involved), same timing as any other post-realize board-level
 * wiring.
 */
void omap_mcspi_attach(DeviceState *dev, int chnum,
                        uint32_t (*txrx)(void *opaque, uint32_t val, int bits),
                        void *opaque);

struct dma_irq_map {
    int ih;
    int intr;
};

/* Only used in OMAP DMA 3.x gigacells */
enum omap_dma_port {
    emiff = 0,
    emifs,
    imif,   /* omap16xx: ocp_t1 */
    tipb,
    local,  /* omap16xx: ocp_t2 */
    tipb_mpui,
    __omap_dma_port_last,
};

typedef enum {
    constant = 0,
    post_incremented,
    single_index,
    double_index,
} omap_dma_addressing_t;

/* Only used in OMAP DMA 3.x gigacells */
struct omap_dma_lcd_channel_s {
    enum omap_dma_port src;
    hwaddr src_f1_top;
    hwaddr src_f1_bottom;
    hwaddr src_f2_top;
    hwaddr src_f2_bottom;

    /* Destination port is fixed.  */
    int interrupts;
    int condition;
    int dual;

    int current_frame;
    hwaddr phys_framebuffer[2];
    qemu_irq irq;
    struct omap_mpu_state_s *mpu;
} *omap_dma_get_lcdch(struct soc_dma_s *s);

/*
 * DMA request numbers for OMAP1
 * See /usr/include/asm-arm/arch-omap/dma.h in Linux.
 */
#define OMAP_DMA_NO_DEVICE         0
#define OMAP_DMA_MCSI1_TX          1
#define OMAP_DMA_MCSI1_RX          2
#define OMAP_DMA_I2C_RX            3
#define OMAP_DMA_I2C_TX            4
#define OMAP_DMA_EXT_NDMA_REQ0     5
#define OMAP_DMA_EXT_NDMA_REQ1     6
#define OMAP_DMA_UWIRE_TX          7
#define OMAP_DMA_MCBSP1_TX         8
#define OMAP_DMA_MCBSP1_RX         9
#define OMAP_DMA_MCBSP3_TX         10
#define OMAP_DMA_MCBSP3_RX         11
#define OMAP_DMA_UART1_TX          12
#define OMAP_DMA_UART1_RX          13
#define OMAP_DMA_UART2_TX          14
#define OMAP_DMA_UART2_RX          15
#define OMAP_DMA_MCBSP2_TX         16
#define OMAP_DMA_MCBSP2_RX         17
#define OMAP_DMA_UART3_TX          18
#define OMAP_DMA_UART3_RX          19
#define OMAP_DMA_CAMERA_IF_RX      20
#define OMAP_DMA_MMC_TX            21
#define OMAP_DMA_MMC_RX            22
#define OMAP_DMA_USB_W2FC_RX0      26
#define OMAP_DMA_USB_W2FC_RX1      27
#define OMAP_DMA_USB_W2FC_RX2      28
#define OMAP_DMA_USB_W2FC_TX0      29
#define OMAP_DMA_USB_W2FC_TX1      30
#define OMAP_DMA_USB_W2FC_TX2      31

struct omap_uart_s;
struct omap_uart_s *omap_uart_init(hwaddr base,
                qemu_irq irq, omap_clk fclk, omap_clk iclk,
                qemu_irq txdma, qemu_irq rxdma,
                const char *label, Chardev *chr);
void omap_uart_reset(struct omap_uart_s *s);
MemoryRegion *omap_uart_get_iomem(struct omap_uart_s *s);

struct omap_mpuio_s;

struct omap_uwire_s;

struct I2SCodec {
    void *opaque;

    /* The CPU can call this if it is generating the clock signal on the
     * i2s port.  The CODEC can ignore it if it is set up as a clock
     * master and generates its own clock.  */
    void (*set_rate)(void *opaque, int in, int out);

    void (*tx_swallow)(void *opaque);
    qemu_irq rx_swallow;
    qemu_irq tx_start;

    int tx_rate;
    int cts;
    int rx_rate;
    int rts;

    struct i2s_fifo_s {
        uint8_t *fifo;
        int len;
        int start;
        int size;
    } in, out;
};
struct omap_mcbsp_s;
void omap_mcbsp_i2s_attach(struct omap_mcbsp_s *s, I2SCodec *slave);

/* omap_lcdc.c */
struct omap_lcd_panel_s;
void omap_lcdc_reset(struct omap_lcd_panel_s *s);
struct omap_lcd_panel_s *omap_lcdc_init(MemoryRegion *sysmem,
                                        hwaddr base,
                                        qemu_irq irq,
                                        struct omap_dma_lcd_channel_s *dma,
                                        omap_clk clk);

/* omap_mmc.c */
#define TYPE_OMAP_MMC "omap-mmc"
OBJECT_DECLARE_SIMPLE_TYPE(OMAPMMCState, OMAP_MMC)

DeviceState *omap_mmc_init(hwaddr base,
                           MemoryRegion *sysmem,
                           qemu_irq irq, qemu_irq dma[], omap_clk clk);
/* TODO: clock framework (see above) */
void omap_mmc_set_clk(DeviceState *dev, omap_clk clk);


/* omap_i2c.c */
I2CBus *omap_i2c_bus(DeviceState *omap_i2c);

struct omap_mpu_state_s {
    enum omap_mpu_model {
        omap310,
        omap1510,
        omap1610,
        omap1710,
        omap2410,
        omap2420,
        omap2422,
        omap2423,
        omap2430,
        omap3430,
        omap3630,
    } mpu_model;

    ARMCPU *cpu;

    qemu_irq *drq;

    qemu_irq wakeup;

    MemoryRegion ulpd_pm_iomem;
    MemoryRegion pin_cfg_iomem;
    MemoryRegion id_iomem;
    MemoryRegion id_iomem_e18;
    MemoryRegion id_iomem_ed4;
    MemoryRegion id_iomem_e20;
    MemoryRegion mpui_iomem;
    MemoryRegion tcmi_iomem;
    MemoryRegion clkm_iomem;
    MemoryRegion clkdsp_iomem;
    MemoryRegion mpui_io_iomem;
    MemoryRegion tap_iomem;
    MemoryRegion imif_ram;
    MemoryRegion emiff_ram;
    MemoryRegion sdram;
    MemoryRegion sram;

    struct omap_dma_port_if_s {
        uint32_t (*read[3])(struct omap_mpu_state_s *s,
                        hwaddr offset);
        void (*write[3])(struct omap_mpu_state_s *s,
                        hwaddr offset, uint32_t value);
        int (*addr_valid)(struct omap_mpu_state_s *s,
                        hwaddr addr);
    } port[__omap_dma_port_last];

    unsigned long sdram_size;
    unsigned long sram_size;

    /* MPUI-TIPB peripherals */
    struct omap_uart_s *uart[4];

    DeviceState *gpio;

    struct omap_mcbsp_s *mcbsp1;
    struct omap_mcbsp_s *mcbsp3;

    /* MPU public TIPB peripherals */
    struct omap_32khz_timer_s *os_timer;

    struct omap_mmc_s *mmc;

    struct omap_mpuio_s *mpuio;

    struct omap_uwire_s *microwire;

    struct omap_pwl_s *pwl;
    struct omap_pwt_s *pwt;
    DeviceState *i2c[3];

    struct omap_rtc_s *rtc;

    struct omap_mcbsp_s *mcbsp2;

    struct omap_lpg_s *led[2];

    /* MPU private TIPB peripherals */
    DeviceState *ih[2];

    struct soc_dma_s *dma;
    DeviceState *sdma;

    struct omap_mpu_timer_s *timer[3];
    struct omap_watchdog_timer_s *wdt;

    struct omap_lcd_panel_s *lcd;

    uint32_t ulpd_pm_regs[21];
    int64_t ulpd_gauge_start;

    uint32_t func_mux_ctrl[14];
    uint32_t comp_mode_ctrl[1];
    uint32_t pull_dwn_ctrl[4];
    uint32_t gate_inh_ctrl[1];
    uint32_t voltage_ctrl[1];
    uint32_t test_dbg_ctrl[1];
    uint32_t mod_conf_ctrl[1];
    int compat1509;

    uint32_t mpui_ctrl;

    struct omap_tipb_bridge_s *private_tipb;
    struct omap_tipb_bridge_s *public_tipb;

    uint32_t tcmi_regs[17];

    struct dpll_ctl_s *dpll[3];

    omap_clk clks;
    struct {
        int cold_start;
        int clocking_scheme;
        uint16_t arm_ckctl;
        uint16_t arm_idlect1;
        uint16_t arm_idlect2;
        uint16_t arm_ewupct;
        uint16_t arm_rstct1;
        uint16_t arm_rstct2;
        uint16_t arm_ckout1;
        int dpll1_mode;
        uint16_t dsp_idlect1;
        uint16_t dsp_idlect2;
        uint16_t dsp_rstct2;
    } clkm;

    /* OMAP2-only peripherals */
    struct omap_l4_s *l4;

    struct omap_gp_timer_s *gptimer[12];
    struct omap_synctimer_s *synctimer;

    struct omap_prcm_s *prcm;
    struct omap_sdrc_s *sdrc;
    struct omap_gpmc_s *gpmc;
    struct omap_sysctl_s *sysc;

    DeviceState *mcspi[4];

    DeviceState *dss;
    DeviceState *sgx;
    DeviceState *mcbsp[5];
    DeviceState *usbotg;
    DeviceState *vpfe;

    struct omap_eac_s *eac;
    MemoryRegion bootrom;
    int bootrom_initialized;

    /* OMAP3-only */
    struct omap3_prm_s *omap3_prm;
    struct omap3_cm_s *omap3_cm;
    struct omap3_wdt_s *omap3_mpu_wdt;
    struct omap3_l3_s *omap3_l3;
    struct omap3_scm_s *omap3_scm;
    struct omap3_sms_s *omap3_sms;
    DeviceState *omap3_mmc[3];
    DeviceState *omap3_usb_otg;
    DeviceState *omap3_usb_host;
    DeviceState *omap3_usb_ohci;
    ram_addr_t bootrom_base;
};

/* omap1.c */
struct omap_mpu_state_s *omap310_mpu_init(MemoryRegion *sdram,
                const char *core);

#define OMAP_BAD_REG(paddr)        \
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Bad register %#08"HWADDR_PRIx"\n", \
                      __func__, paddr)
#define OMAP_RO_REG(paddr)     \
        qemu_log_mask(LOG_GUEST_ERROR, "%s: Read-only register %#08" \
                                       HWADDR_PRIx "\n", \
                      __func__, paddr)

#define OMAP_MPUI_REG_MASK     0x000007ff

/*
 * OMAP3-specific declarations, ported from qemu-linaro 2014.01 for
 * GM "CCR" MyLink board support (see hw/arm/ccr.c, hw/arm/omap3.c,
 * hw/misc/omap3_boot.c, hw/sd/omap3_mmc.c).
 */
struct omap_mpu_state_s *omap3_mpu_init(MemoryRegion *sysmem,
                                        int model,
                                        unsigned long sdram_size,
                                        Chardev *chr_uart1,
                                        Chardev *chr_uart2,
                                        Chardev *chr_uart3,
                                        Chardev *chr_uart4);

void omap3_mmc_attach(DeviceState *dev, BlockBackend *blk,
                      int is_spi, int is_mmc);

void omap3_boot_rom_init(struct omap_mpu_state_s *s);
void omap3_boot_rom_emu(struct omap_mpu_state_s *s);

/*
 * Forward declaration so every use of "struct omap_target_agent_s *"
 * below (including in the function declarations immediately
 * following) refers to the same tag as its full definition further
 * down in this file -- without this, each early use as a bare
 * function-parameter forward reference creates its own
 * function-scoped, mutually-incompatible copy of the tag ([-Wvisibility]),
 * which then conflicts with the real struct's own declarations.
 */
struct omap_target_agent_s;

struct omap_gp_timer_s *omap_gp_timer_init(struct omap_target_agent_s *ta,
                qemu_irq irq, omap_clk fclk, omap_clk iclk);
void omap_gp_timer_reset(struct omap_gp_timer_s *s);
void omap_gp_timer_change_clk(struct omap_gp_timer_s *timer);

struct omap_synctimer_s;
struct omap_synctimer_s *omap_synctimer_init(struct omap_target_agent_s *ta,
                struct omap_mpu_state_s *mpu, omap_clk fclk, omap_clk iclk);
void omap_synctimer_reset(struct omap_synctimer_s *s);

void omap_tap_init(struct omap_target_agent_s *ta,
                struct omap_mpu_state_s *mpu);

/* OMAP2 l4 Interconnect */
struct omap_l4_s;
struct omap_l4_region_s;
typedef enum {
    L4TYPE_GENERIC = 0, /* not mapped by default, must be mapped separately */
    L4TYPE_IA,          /* initiator agent */
    L4TYPE_TA,          /* target agent */
    L4TYPE_LA,          /* link register agent */
    L4TYPE_AP           /* address protection */
} omap3_l4_region_type_t;
/*
 * Unified agent-info struct (modern omap_l4.c's omap_l4ta_get() takes
 * this single type for both OMAP2 and OMAP3 -- the separate
 * omap2_l4_agent_info_s/omap3_l4_agent_info_s types from the 2014
 * source were consolidated into this one at some point after that).
 */
struct omap_l4_agent_info_s {
    int ta;
    int region;
    int regions;
    int ta_region;
};
struct omap_target_agent_s {
    MemoryRegion iomem;
    struct omap_l4_s *bus;
    int regions;
    const struct omap_l4_region_s *start;
    hwaddr base;
    uint32_t component;
    uint32_t control;
    uint32_t control_h; /* OMAP3 only */
    uint32_t status;
};
struct omap_l4_region_s {
    hwaddr offset;
    size_t size;
    int access; /* omap3_l4_region_type_t for OMAP3 */
};
struct omap_l4_s *omap_l4_init(MemoryRegion *address_space,
                               hwaddr base, int ta_num);
struct omap_target_agent_s *omap_l4ta_get(
    struct omap_l4_s *bus,
    const struct omap_l4_region_s *regions,
    const struct omap_l4_agent_info_s *agents,
    int cs);
hwaddr omap_l4_attach(struct omap_target_agent_s *ta,
                                         int region, MemoryRegion *mr);
hwaddr omap_l4_region_base(struct omap_target_agent_s *ta,
                                       int region);
hwaddr omap_l4_region_size(struct omap_target_agent_s *ta,
                                       int region);

/* OMAP2 SDRAM controller */
struct omap_sdrc_s;
struct omap_sdrc_s *omap_sdrc_init(MemoryRegion *sysmem,
                                   hwaddr base);
void omap_sdrc_reset(struct omap_sdrc_s *s);

/* OMAP3 general purpose memory controller */
struct omap_gpmc_s;
struct omap_gpmc_s *omap_gpmc_init(MemoryRegion *sysmem, hwaddr base);
void omap_gpmc_reset(struct omap_gpmc_s *s);
void omap_gpmc_attach(struct omap_gpmc_s *s, int cs, MemoryRegion *iomem);
# define cpu_is_omap310(cpu)		(cpu->mpu_model == omap310)
# define cpu_is_omap1510(cpu)		(cpu->mpu_model == omap1510)
# define cpu_is_omap2410(cpu)		(cpu->mpu_model == omap2410)
# define cpu_is_omap2420(cpu)		(cpu->mpu_model == omap2420)
# define cpu_is_omap2430(cpu)		(cpu->mpu_model == omap2430)
# define cpu_is_omap3430(cpu)		(cpu->mpu_model == omap3430)
# define cpu_is_omap3630(cpu)           (cpu->mpu_model == omap3630)
# define cpu_class_omap3(cpu) \
        (cpu_is_omap3430(cpu) || cpu_is_omap3630(cpu))

#define OMAP_FMT_plx "%#08" HWADDR_PRIx
#define OMAP_8B_REG(paddr)
#define OMAP_16B_REG(paddr)
#define OMAP_32B_REG(paddr)

uint32_t omap_badwidth_read8(void *opaque, hwaddr addr);
void omap_badwidth_write8(void *opaque, hwaddr addr,
                uint32_t value);
uint32_t omap_badwidth_read16(void *opaque, hwaddr addr);
void omap_badwidth_write16(void *opaque, hwaddr addr,
                uint32_t value);
uint32_t omap_badwidth_read32(void *opaque, hwaddr addr);
void omap_badwidth_write32(void *opaque, hwaddr addr,
                uint32_t value);

#define OMAP_INT_3XXX_EMUINT        0  /* MPU emulation */
#define OMAP_INT_3XXX_COMMTX        1  /* MPU emulation */
#define OMAP_INT_3XXX_COMMRX        2  /* MPU emulation */
#define OMAP_INT_3XXX_BENCH         3  /* MPU emulation */
#define OMAP_INT_3XXX_MCBSP2_ST_IRQ 4  /* Sidetone MCBSP2 overflow */
#define OMAP_INT_3XXX_MCBSP3_ST_IRQ 5  /* Sidetone MCBSP3 overflow */
#define OMAP_INT_3XXX_SSM_ABORT_IRQ 6
#define OMAP_INT_3XXX_SYS_NIRQ      7  /* External source (active low) */
#define OMAP_INT_3XXX_D2D_FW_IRQ    8
#define OMAP_INT_3XXX_SMX_DBG_IRQ   9  /* L3 interconnect error for debug */
#define OMAP_INT_3XXX_SMX_APP_IRQ   10 /* L3 interconnect error for application */
#define OMAP_INT_3XXX_PRCM_MPU_IRQ  11 /* PRCM module IRQ */
#define OMAP_INT_3XXX_SDMA_IRQ0     12 /* System DMA request 0 */ 
#define OMAP_INT_3XXX_SDMA_IRQ1     13 /* System DMA request 1 */
#define OMAP_INT_3XXX_SDMA_IRQ2     14 /* System DMA request 2 */
#define OMAP_INT_3XXX_SDMA_IRQ3     15 /* System DMA request 3 */
#define OMAP_INT_3XXX_MCBSP1_IRQ    16 /* MCBSP module 1 IRQ */
#define OMAP_INT_3XXX_MCBSP2_IRQ    17 /* MCBSP module 2 IRQ */
#define OMAP_INT_3XXX_SR1_IRQ       18 /* SmartReflex 1 */
#define OMAP_INT_3XXX_SR2_IRQ       19 /* SmartReflex 2 */
#define OMAP_INT_3XXX_GPMC_IRQ      20 /* General-purpose memory controller module */ 
#define OMAP_INT_3XXX_SGX_IRQ       21 /* 2D/3D graphics module */
#define OMAP_INT_3XXX_MCBSP3_IRQ    22 /* MCBSP module 3 */
#define OMAP_INT_3XXX_MCBSP4_IRQ    23 /* MCBSP module 4 */
#define OMAP_INT_3XXX_CAM_IRQ0      24 /* Camera interface request 0 */
#define OMAP_INT_3XXX_DSS_IRQ       25 /* Display subsystem module */
#define OMAP_INT_3XXX_MAIL_U0_MPU   26 /* Mailbox user 0 request */
#define OMAP_INT_3XXX_MCBSP5_IRQ    27 /* MCBSP module 5 */
#define OMAP_INT_3XXX_IVA2_MMU_IRQ  28 /* IVA2 MMU */
#define OMAP_INT_3XXX_GPIO1_MPU_IRQ 29 /* GPIO module 1 */
#define OMAP_INT_3XXX_GPIO2_MPU_IRQ 30 /* GPIO module 2 */
#define OMAP_INT_3XXX_GPIO3_MPU_IRQ 31 /* GPIO module 3 */
#define OMAP_INT_3XXX_GPIO4_MPU_IRQ 32 /* GPIO module 4 */
#define OMAP_INT_3XXX_GPIO5_MPU_IRQ 33 /* GPIO module 5 */
#define OMAP_INT_3XXX_GPIO6_MPU_IRQ 34 /* GPIO module 6 */
#define OMAP_INT_3XXX_USIM_IRQ      35
#define OMAP_INT_3XXX_WDT3_IRQ      36 /* Watchdog timer module 3 overflow */
#define OMAP_INT_3XXX_GPT1_IRQ      37 /* General-purpose timer module 1 */
#define OMAP_INT_3XXX_GPT2_IRQ      38 /* General-purpose timer module 2 */
#define OMAP_INT_3XXX_GPT3_IRQ      39 /* General-purpose timer module 3 */
#define OMAP_INT_3XXX_GPT4_IRQ      40 /* General-purpose timer module 4 */
#define OMAP_INT_3XXX_GPT5_IRQ      41 /* General-purpose timer module 5 */
#define OMAP_INT_3XXX_GPT6_IRQ      42 /* General-purpose timer module 6 */
#define OMAP_INT_3XXX_GPT7_IRQ      43 /* General-purpose timer module 7 */
#define OMAP_INT_3XXX_GPT8_IRQ      44 /* General-purpose timer module 8 */
#define OMAP_INT_3XXX_GPT9_IRQ      45 /* General-purpose timer module 9 */
#define OMAP_INT_3XXX_GPT10_IRQ     46 /* General-purpose timer module 10 */
#define OMAP_INT_3XXX_GPT11_IRQ     47 /* General-purpose timer module 11 */
#define OMAP_INT_3XXX_MCSPI4_IRQ    48 /* MCSPI module 4 */
#define OMAP_INT_3XXX_SHA1MD52_IRQ  49
#define OMAP_INT_3XXX_FPKA_READY    50
#define OMAP_INT_3XXX_SHA1MD51_IRQ  51
#define OMAP_INT_3XXX_RNG_IRQ       52
#define OMAP_INT_3XXX_MG_IRQ        53
#define OMAP_INT_3XXX_MCBSP4_IRQ_TX 54 /* MCBSP module 4 transmit */
#define OMAP_INT_3XXX_MCBSP4_IRQ_RX 55 /* MCBSP module 4 receive */
#define OMAP_INT_3XXX_I2C1_IRQ      56 /* I2C module 1 */
#define OMAP_INT_3XXX_I2C2_IRQ      57 /* I2C module 2 */
#define OMAP_INT_3XXX_HDQ_IRQ       58 /* HDQ/1-Wire */
#define OMAP_INT_3XXX_MCBSP1_IRQ_TX 59 /* MCBSP module 1 transmit */
#define OMAP_INT_3XXX_MCBSP1_IRQ_RX 60 /* MCBSP module 1 receive */
#define OMAP_INT_3XXX_I2C3_IRQ      61 /* I2C module 3 */
#define OMAP_INT_3XXX_MCBSP2_IRQ_TX 62 /* MCBSP module 2 transmit */
#define OMAP_INT_3XXX_MCBSP2_IRQ_RX 63 /* MCBSP module 2 receive */
#define OMAP_INT_3XXX_FPKA_ERROR    64
#define OMAP_INT_3XXX_MCSPI1_IRQ    65 /* MCSPI module 1 */
#define OMAP_INT_3XXX_MCSPI2_IRQ    66 /* MCSPI module 2 */
/* IRQ67 is reserved */
/* IRQ68 is reserved */
/* IRQ69 is reserved */
/* IRQ70 is reserved */
/* IRQ71 is reserved on plain OMAP3530 -- but AM3517 (this board) adds the
 * High-Speed USB OTG controller here (TRM SPRUGR0C's interrupt table,
 * "M_IRQ_71 USBOTG_INT"); confirmed real, not reserved, on this SoC. */
#define OMAP_INT_3XXX_USBOTG_IRQ    71 /* AM3517 High-Speed USB OTG (Mentor MUSB-HDRC) */
#define OMAP_INT_3XXX_UART1_IRQ     72 /* UART module 1 */
#define OMAP_INT_3XXX_UART2_IRQ     73 /* UART module 2 */
#define OMAP_INT_3XXX_UART3_IRQ     74 /* UART module 3 (also infrared)*/
#define OMAP_INT_3XXX_PBIAS_IRQ     75 /* Merged interrupt for PBIASlite1 and 2 */
#define OMAP_INT_3XXX_OHCI_IRQ      76 /* OHCI controller HSUSB MP Host interrupt */
#define OMAP_INT_3XXX_EHCI_IRQ      77 /* EHCI controller HSUSB MP Host interrupt */
#define OMAP_INT_3XXX_TLL_IRQ       78 /* HSUSB MP TLL interrupt */
/* IRQ79 is reserved */
#define OMAP_INT_3XXX_UART4_IRQ     80 /* UART module 4 (OMAP3630 only) */
#define OMAP_INT_3XXX_MCBSP5_IRQ_TX 81 /* MCBSP module 5 transmit */
#define OMAP_INT_3XXX_MCBSP5_IRQ_RX 82 /* MCBSP module 5 receive */
#define OMAP_INT_3XXX_MMC1_IRQ      83 /* MMC/SD module 1 */
/* "MS" (Memory Stick) is this vector's plain-OMAP3530 meaning; AM3517
 * (this board) repurposes it for UART4 -- the AM35XX-only 4th UART at
 * L4ID_UART4_AM35XX/0x4809e000 (a different peripheral instance from
 * OMAP_INT_3XXX_UART4_IRQ=80 above, which is the OMAP3630-native UART4
 * this board doesn't have). Confirmed via this unit's own
 * sys_manager.conf (devc-seromap's `0x4809E000^2,84` module-5/ser3
 * entry -- the trailing 84 is the IRQ number in QNX's own config
 * syntax) -- same per-variant vector-reuse situation as IRQ71/IRQ88.
 * Kept the old name as an alias since nothing in this port uses it. */
#define OMAP_INT_3XXX_MS_IRQ		84
#define OMAP_INT_3XXX_UART4_AM35XX_IRQ  84 /* AM3517 AM35XX-variant UART4 */
/* IRQ85 is reserved */
#define OMAP_INT_3XXX_MMC2_IRQ		86 /* MMC/SD module 2 */
#define OMAP_INT_3XXX_MPU_ICR_IRQ   87 /* MPU ICR */
/* "D2DFRINT / 3G coprocessor" is this vector's plain-OMAP3530 meaning;
 * AM3517 (this board) repurposes it for VPFE instead (TRM SPRUGR0C's
 * interrupt table, "M_IRQ_88 CCDC_VD0_INT") -- same per-variant
 * vector-reuse situation as IRQ71. Kept the old name as an alias since
 * nothing in this port actually uses it. */
#define OMAP_INT_3XXX_D2DFRINT      88 /* 3G coprocessor (OMAP3530 only) */
#define OMAP_INT_3XXX_CCDC_VD0_IRQ  88 /* AM3517 VPFE interrupt 0 */
#define OMAP_INT_3XXX_MCBSP3_IRQ_TX 89 /* MCBSP module 3 transmit */
#define OMAP_INT_3XXX_MCBSP3_IRQ_RX 90 /* MCBSP module 3 receive */
#define OMAP_INT_3XXX_MCSPI3_IRQ    91 /* MCSPI module 3 */
#define OMAP_INT_3XXX_HSUSB_MC      92 /* High-Speed USB OTG controller */
#define OMAP_INT_3XXX_HSUSB_DMA     93 /* High-Speed USB OTG DMA controller */
#define OMAP_INT_3XXX_MMC3_IRQ      94 /* MMC/SD module 3 */
#define OMAP_INT_3XXX_GPT12_IRQ     95 /* General-purpose timer module 12 */


struct soc_dma_s *omap3_dma4_init(struct omap_target_agent_s *ta,
                                  struct omap_mpu_state_s *mpu,
                                  qemu_irq *irqs, int chans,
                                  omap_clk iclk, omap_clk fclk);

/* DMA request numbers for the OMAP3. */
#define OMAP3XXX_DMA_NO_DEVICE        0

#define OMAP3XXX_DMA_EXT_DMAREQ0      2
#define OMAP3XXX_DMA_EXT_DMAREQ1      3
#define OMAP3XXX_DMA_GPMC             4

#define OMAP3XXX_DMA_DSS_LINETRIGGER  6
#define OMAP3XXX_DMA_EXT_DMAREQ2      7

#define OMAP3XXX_DMA_SPI3_TX0         15
#define OMAP3XXX_DMA_SPI3_RX0         16
#define OMAP3XXX_DMA_MCBSP3_TX        17
#define OMAP3XXX_DMA_MCBSP3_RX        18
#define OMAP3XXX_DMA_MCBSP4_TX        19
#define OMAP3XXX_DMA_MCBSP4_RX        20
#define OMAP3XXX_DMA_MCBSP5_TX        21
#define OMAP3XXX_DMA_MCBSP5_RX        22
#define OMAP3XXX_DMA_SPI3_TX1         23
#define OMAP3XXX_DMA_SPI3_RX1         24
#define OMAP3XXX_DMA_I2C3_TX          25
#define OMAP3XXX_DMA_I2C3_RX          26
#define OMAP3XXX_DMA_I2C1_TX          27
#define OMAP3XXX_DMA_I2C1_RX          28
#define OMAP3XXX_DMA_I2C2_TX          29
#define OMAP3XXX_DMA_I2C2_RX          30
#define OMAP3XXX_DMA_MCBSP1_TX        31
#define OMAP3XXX_DMA_MCBSP1_RX        32
#define OMAP3XXX_DMA_MCBSP2_TX        33
#define OMAP3XXX_DMA_MCBSP2_RX        34
#define OMAP3XXX_DMA_SPI1_TX0         35
#define OMAP3XXX_DMA_SPI1_RX0         36
#define OMAP3XXX_DMA_SPI1_TX1         37
#define OMAP3XXX_DMA_SPI1_RX1         38
#define OMAP3XXX_DMA_SPI1_TX2         39
#define OMAP3XXX_DMA_SPI1_RX2         40
#define OMAP3XXX_DMA_SPI1_TX3         41
#define OMAP3XXX_DMA_SPI1_RX3         42
#define OMAP3XXX_DMA_SPI2_TX0         43
#define OMAP3XXX_DMA_SPI2_RX0         44
#define OMAP3XXX_DMA_SPI2_TX1         45
#define OMAP3XXX_DMA_SPI2_RX1         46
#define OMAP3XXX_DMA_MMC2_TX          47
#define OMAP3XXX_DMA_MMC2_RX          48
#define OMAP3XXX_DMA_UART1_TX         49
#define OMAP3XXX_DMA_UART1_RX         50
#define OMAP3XXX_DMA_UART2_TX         51
#define OMAP3XXX_DMA_UART2_RX         52
#define OMAP3XXX_DMA_UART3_TX         53
#define OMAP3XXX_DMA_UART3_RX         54

#define OMAP3XXX_DMA_MMC1_TX          61
#define OMAP3XXX_DMA_MMC1_RX          62
#define OMAP3XXX_DMA_MS               63
#define OMAP3XXX_DMA_EXT_DMAREQ3      64
#define OMAP3XXX_DMA_AES2_TX          65
#define OMAP3XXX_DMA_AES2_RX          66
#define OMAP3XXX_DMA_DES2_TX          67
#define OMAP3XXX_DMA_DES2_RX          68
#define OMAP3XXX_DMA_SHA1MD5_RX       69
#define OMAP3XXX_DMA_SPI4_TX0         70
#define OMAP3XXX_DMA_SPI4_RX0         71
#define OMAP3XXX_DMA_DSS0             72
#define OMAP3XXX_DMA_DSS1             73
#define OMAP3XXX_DMA_DSS2             74
#define OMAP3XXX_DMA_DSS3             75

#define OMAP3XXX_DMA_MMC3_TX          77
#define OMAP3XXX_DMA_MMC3_RX          78
#define OMAP3XXX_DMA_USIM_TX          79
#define OMAP3XXX_DMA_USIM_RX          80
#define OMAP3XXX_DMA_UART4_TX         81
#define OMAP3XXX_DMA_UART4_RX         82


#endif
