/*
 * v850fake module: PowerManager wakeup handshake -- module 0x25, dst
 * key 0x05, request opcode 0xa1.
 *
 * Recovered 2026-12-06 by decompiling the real SS_PowerManager binary
 * (QNX/GM_Volt_22222221/fs0_extracted/elf_0x20840000; see LOG.md). See
 * v850fake.c for the link/message framing this rides on.
 *
 * SS_PowerManager's request builder (FUN_00104ac4) hardcodes
 * src=0x03/dst=0x05/msg=0xa1 and total length P[3]=5, with data[0] a
 * *wakeup level* (1, 2 or 3 -- not a retry counter): 1 = "wake up,
 * V850" sent at startup, 2/3 = "Wakeup Complete Level 2/3"
 * notifications (FUN_00109634/FUN_00109414). Its NO_APP_CMD_RESPONSE
 * timer escalates 1 -> 2 -> 3 on its own ("Forcing a move from Power
 * Lvl 1 to 2 because of a timeout!") when it never gets an answer.
 *
 * Its inbound dispatcher (FUN_00109858) switches on the received opcode
 * byte: 0x37 IPC_OPC_WAKEUP (the answer it waits for: pulses its state
 * machine with code 2 and parses level/type/factor/reset-reason, see
 * V850FAKE_PM_WAKEUP_*), 0x90 SHUTDOWN_REQ, 0x91 FBL_REFLASH_MODE_ENTRY,
 * 0x53 V850_VER_INFO_NTFY (log only), and 0xa2 HEARTBEAT_CHECK_REQ
 * (log only). An earlier version of this device replied to a1 with a2 --
 * a guess ("request msg + 1") that turned out to be a *different*
 * opcode PowerManager just logs and ignores. So: a1/data[0]==1 is
 * answered with a V850 -> PowerManager 0x37 wakeup message
 * (src=0x05, dst=0x03, P[3] = TOTAL length 9, as every PowerManager
 * message uses); a1/2 and a1/3 are notifications and get no reply.
 */

#include "qemu/osdep.h"
#include "v850fake_priv.h"

/*
 * Module 0x25 / OPCID 0xa1 -- see this file's header comment.
 */
enum {
    V850FAKE_MODULE_PM_WAKEUP = 0x25,  /* module id behind dst key 0x05 */
    V850FAKE_PM_WAKEUP_OPCID = 0xa1,   /* PowerManager -> V850 request;
                                        * data[0] = wakeup level 1/2/3 */
    V850FAKE_PM_OPC_WAKEUP = 0x37,     /* IPC_OPC_WAKEUP, V850 -> PM */
    V850FAKE_PM_OPC_SYSMGR_CURRENT_ERROR = 0x30, /* SysMgr -> V850 */
    V850FAKE_PM_OPC_SYSMGR_ERROR_REPORT = 0x3a,  /* SysMgr -> V850 */
};

/*
 * IPC_OPC_WAKEUP (0x37) payload, parsed by SS_PowerManager FUN_00104b9c /
 * FUN_001065ec. data[] follows the 4-byte header (src,dst,op,len).
 */
#define V850FAKE_PM_WAKEUP_LEVEL    3   /* 1=L1, 2=L2, else L3; the real V850 (FUN_00049dfe) sends 3 */
#define V850FAKE_PM_WAKEUP_COLD     1   /* type: nonzero=COLD, 0=WARM */
#define V850FAKE_PM_WAKEUP_ACC_ON   1   /* factor: 0=UNUSED, 1=ACC-ON */
#define V850FAKE_PM_WAKEUP_RESET    0   /* LastReasonForReset */


/*
 * SS_SysMgr module ids (u8ModuleID in sys_manager.conf, extracted from the
 * image at QNX/GM_Volt_22222221/sys_manager.conf.extracted), used to name the
 * module in 0x3a error reports. Ids are SysMgr's own numbering, not IPC keys.
 */
static const struct { uint8_t id; const char *name; } pm_sysmgr_modules[] = {
    { 1, "io-audio" },
    { 2, "devb-mmcsd-pasa-ccr" },
    { 3, "devc-seromap" },
    { 4, "devc-seromap" },
    { 5, "devc-seromap" },
    { 6, "devc-seromap" },
    { 7, "slogger" },
    { 8, "pipe" },
    { 9, "mqueue" },
    { 10, "i2c-omap35xx" },
    { 11, "i2c-omap35xx" },
    { 12, "io-usb" },
    { 13, "io-display" },
    { 14, "spi-master" },
    { 15, "spi-master" },
    { 16, "spi-master" },
    { 17, "pvrsrvd" },
    { 18, "io-fs-media" },
    { 19, "io-fs-media" },
    { 20, "io-winmgr" },
    { 21, "random" },
    { 22, "NS_ServiceDirectory" },
    { 23, "NS_SharedMem" },
    { 24, "NS_NPService" },
    { 25, "SS_SystemManager" },
    { 26, "SS_HeartBeat" },
    { 27, "SS_SCM_IPC" },
    { 28, "SS_TSI" },
    { 29, "SS_RVC" },
    { 30, "SS_PowerManager" },
    { 31, "SS_StalkerSequencer" },
    { 32, "APP_AudioCuePlayer" },
    { 33, "MM_AnimationServiceUnified" },
    { 34, "NAV_TimeStamp" },
    { 35, "HMI" },
    { 36, "HMI_AL" },
    { 37, "APP_AudioCueMgr" },
    { 38, "slm" },
    { 39, "qdb" },
    { 40, "mcd" },
    { 41, "APP_SUM" },
    { 42, "devb-mmcsd-pasa-ccr" },
    { 43, "NAV_Manager" },
    { 44, "NAV_AddressBookMgr" },
    { 45, "NAV_XM_Traffic" },
    { 46, "nav" },
    { 47, "gracenote_srvr" },
    { 48, "io-media-generic" },
    { 49, "mme-generic" },
    { 50, "MM_Service" },
    { 51, "SS_XM_DataService" },
    { 52, "SS_XM_ChannelGraphics" },
    { 53, "SS_XM_TravelLink" },
    { 54, "SS_J3_Diag_Module" },
    { 55, "MM_InternetAppsDriver" },
    { 56, "NET_BT_ResMgr" },
    { 57, "NET_BT_Service" },
    { 58, "NET_BT_OnstarHMIIf" },
    { 59, "NET_AAP_Service" },
    { 60, "ssp" },
    { 61, "NS_PasLogCapture" },
    { 62, "SS_V850_Proxy" },
    { 63, "NAV_Manager_Proxy" },
};

static const char *pm_sysmgr_module_name(uint8_t id)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(pm_sysmgr_modules); i++) {
        if (pm_sysmgr_modules[i].id == id) {
            return pm_sysmgr_modules[i].name;
        }
    }
    return "unknown module";
}

static struct V850FakeState *pm_state;   /* for v850fake_pm_power(), set on the first PM message */

/*
 * Screen-off / screen-on (VOL/PWR). Real V850: FUN_00049d98 sends IPC_OPC_SHUTDOWN_REQ (0x90, no
 * data) on ignition off -> SS_PowerManager publishes PwrMgr/Power/LevelS -> HMI_AL
 * OnPowerLevelShutdown -> DP 0x1c000127 = 0 (the Volt-background + clock page). A new 0x37 wakeup
 * message publishes Level1 -> DP 0x1c000127 = 2 (normal HMI). Never send anything leading to LevelE.
 * NOT used for the VOL/PWR key: tested 2026-12-09, SHUTDOWN_REQ makes HMI_AL run HMI_Shutdown (black
 * screen) and a later 0x37 does not bring the HMI back. Kept for ignition-off experiments.
 */
void v850fake_pm_power(bool on)
{
    static const uint8_t wake[5] = {
        V850FAKE_PM_WAKEUP_LEVEL, V850FAKE_PM_WAKEUP_COLD, V850FAKE_PM_WAKEUP_ACC_ON, 0,
        V850FAKE_PM_WAKEUP_RESET,
    };

    if (!pm_state) {
        return;
    }
    if (on) {
        v850fake_send(pm_state, &v850fake_mod_pm, 0x05, 0x03, V850FAKE_PM_OPC_WAKEUP, wake, sizeof(wake));
    } else {
        v850fake_send(pm_state, &v850fake_mod_pm, 0x05, 0x03, 0x90, NULL, 0);
    }
}

static bool pm_on_msg(struct V850FakeState *s, const V850FakeModule *self,
                      const V850Msg *m)
{
    pm_state = s;
    uint8_t level;

    /*
     * SS_SysMgr (elf_0x208ab800) -> V850 notifications on this same key.
     * Found 2026-12-08 by hooking the shared IPC send primitive in every
     * process: the "USBUPDT_MID" source byte (0x0c) on these frames is the
     * IPC library's default, not the sender -- SysMgr is.
     *   0x3a = "Error Sent to V850" (FUN_001090c4): data[] = ErrorID,
     *          ModuleID, RequiredActionFromV850, ActionTakenBySystemManager.
     *          Observed: (3, id, 0, 0) then (6, id, 0, 2) for SysMgr
     *          module ids 47/53/63 = gracenote_srvr, SS_XM_TravelLink,
     *          NAV_Manager_Proxy, which are not in this image (launch
     *          fails), i.e. exactly what SysMgr reports.
     *   0x30 = SetSysMgrCurrentError (FUN_0010a49c), no data.
     * SysMgr fires both and moves on (the helpers return void), so there
     * is nothing to answer.
     */
    if (m->id == V850FAKE_PM_OPC_SYSMGR_CURRENT_ERROR) {
        v850fake_log(self, m, "SysMgr current-error notify, no reply "
                     "expected");
        return true;
    }
    if (m->id == V850FAKE_PM_OPC_SYSMGR_ERROR_REPORT && m->data_len >= 4) {
        /*
         * data[1] is SysMgr's module id. data[0] (ErrorID) and data[3]
         * (ActionTaken) are numeric enums whose names are not in the
         * binary; seen so far: error 3 / action 0, then error 6 / action 2
         * (SysMgr's call sites also pass actions 1 and 4).
         */
        v850fake_log(self, m, "SysMgr error report: module %u (%s) -- "
                     "ErrorID=%u (meaning unconfirmed) "
                     "RequiredActionFromV850=%u ActionTakenBySysMgr=%u, "
                     "no reply expected", m->data[1],
                     pm_sysmgr_module_name(m->data[1]), m->data[0],
                     m->data[2], m->data[3]);
        return true;
    }

    if (m->id != V850FAKE_PM_WAKEUP_OPCID || m->p3 < 5) {
        return false;
    }
    level = m->data[0];

    if (level == 1) {
        /* Level 1 = "wake up, V850": answer with IPC_OPC_WAKEUP. */
        const uint8_t wake[5] = {
            V850FAKE_PM_WAKEUP_LEVEL,
            V850FAKE_PM_WAKEUP_COLD,
            V850FAKE_PM_WAKEUP_ACC_ON,
            0,                          /* unused spare byte */
            V850FAKE_PM_WAKEUP_RESET,
        };

        v850fake_log(self, m,
                     "wakeup request (level 1), replying IPC_OPC_WAKEUP "
                     "0x%02x (L1/COLD/ACC-ON)", V850FAKE_PM_OPC_WAKEUP);
        v850fake_reply(s, self, m, V850FAKE_PM_OPC_WAKEUP, wake,
                       sizeof(wake));
    } else {
        v850fake_log(self, m,
                     "wakeup-complete notify (level %u), no reply", level);
        v850fake_hmi_pm_level(level);
    }
    return true;
}

const V850FakeModule v850fake_mod_pm = {
    .name = "PowerManager",
    .dst_key = 0x05,
    .module_id = V850FAKE_MODULE_PM_WAKEUP,
    .p3_is_total = true, /* PowerManager messages: P[3] = total length */
    .on_msg = pm_on_msg,
};
