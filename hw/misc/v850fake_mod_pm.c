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
};

/*
 * IPC_OPC_WAKEUP (0x37) payload, parsed by SS_PowerManager FUN_00104b9c /
 * FUN_001065ec. data[] follows the 4-byte header (src,dst,op,len).
 */
#define V850FAKE_PM_WAKEUP_LEVEL    1   /* 1=L1, 2=L2, else L3 */
#define V850FAKE_PM_WAKEUP_COLD     1   /* type: nonzero=COLD, 0=WARM */
#define V850FAKE_PM_WAKEUP_ACC_ON   1   /* factor: 0=UNUSED, 1=ACC-ON */
#define V850FAKE_PM_WAKEUP_RESET    0   /* LastReasonForReset */


static bool pm_on_msg(struct V850FakeState *s, const V850FakeModule *self,
                      const V850Msg *m)
{
    uint8_t level;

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
