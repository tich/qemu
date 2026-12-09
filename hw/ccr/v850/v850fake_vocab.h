/*
 * v850fake vocabulary: addresses, modules and message ids on the V850 <-> QNX
 * SPI link, as recovered by reverse engineering the QNX side (2026-12-08).
 * See investigations/qnx-panasonic-emulation/LOG.md ("inbound V850->HMI_AL
 * message table") and reference/hmi_al_inbound_ipc_table.txt.
 *
 * Wire frame (type 1): [src][dst][opcode][len][data...].
 *
 *  - QNX -> V850: dst is a V850-side *module address* (V850FakeModAddr), src is
 *    the QNX client's logical address (V850FakeQnxAddr).
 *  - V850 -> QNX: src is a V850FakeModAddr, dst is a V850FakeQnxAddr that
 *    SS_SCM_IPC (IPCTask_LADR_MID_Map_Tbl) maps to a QNX message queue.
 *    HMI_AL (HMI_MID) then dispatches on (src, opcode) through a 61-entry
 *    static table (HandleIPCMessage, elf_0x200ab800 @ 0x13a780, table @ 0x275a18).
 *
 * Only payload layouts that were actually decoded are given as structs; the
 * rest are documented in V850FAKE_INBOUND_LIST's description.
 */
#ifndef V850FAKE_VOCAB_H
#define V850FAKE_VOCAB_H

#include "qemu/osdep.h"

/* QNX client logical addresses (dst of V850->QNX frames, src of QNX->V850). */
enum V850FakeQnxAddr {
    V850FAKE_QNX_POWER_MANAGER = 0x03,  /* queue PowerManager */
    V850FAKE_QNX_SYSMGR        = 0x08,  /* SYSMGR_MID */
    V850FAKE_QNX_USBUPDT       = 0x0c,  /* USBUPDT_MID */
    V850FAKE_QNX_TSI           = 0x33,  /* TSI_MID */
    V850FAKE_QNX_BROWSER_QUE_A = 0x34,  /* BROWSER_QUE */
    V850FAKE_QNX_BROWSER_QUE_B = 0x35,  /* BROWSER_QUE */
    V850FAKE_QNX_AQA           = 0x40,  /* AQA_MID (animation service) */
    V850FAKE_QNX_HMI_A         = 0x52,  /* HMI_MID (HMI_AL) */
    V850FAKE_QNX_CAMERA        = 0x53,  /* CAMERA_MID */
    V850FAKE_QNX_NAVI_QUEUE    = 0x58,  /* NAVI_QUEUE */
    V850FAKE_QNX_NAVI_SPEED    = 0x5a,  /* NAVI_SPEED */
    V850FAKE_QNX_MMP_DIAG_A    = 0x5b,  /* MMP_DIAG_MID */
    V850FAKE_QNX_BT            = 0x6e,  /* BT_MID */
    V850FAKE_QNX_HMI_B         = 0x71,  /* HMI_MID */
    V850FAKE_QNX_AAP           = 0x72,  /* AAP_MID */
    V850FAKE_QNX_WIFI          = 0x8f,  /* WIFI_MID */
    V850FAKE_QNX_MMP_DIAG_B    = 0xaa,  /* MMP_DIAG_MID */
    V850FAKE_QNX_V850_PROXY    = 0xab,  /* V850_PROXY_MID */
    V850FAKE_QNX_XM_DATA       = 0xc6,  /* XM_DATA_MID */
    V850FAKE_QNX_MEDIA_SERVICE = 0xd0,  /* MediaService */
    V850FAKE_QNX_HMI_C         = 0xe8,  /* HMI_MID */
};

/*
 * SS_SCM_IPC's queue index (IPCTask_LADR_MID_Map_Tbl value) for each QNX client
 * queue; index order of the destination name table at 0x165e0 in SS_SCM_IPC.
 */
enum V850FakeQnxQueue {
    V850FAKE_Q_NULL_MID = 0, V850FAKE_Q_MEDIA_SERVICE = 1, V850FAKE_Q_HMI_MID = 2,
    V850FAKE_Q_AQA_MID = 3, V850FAKE_Q_POWER_MANAGER = 4, V850FAKE_Q_IPC_MID = 5,
    V850FAKE_Q_MMP_DIAG_MID = 6, V850FAKE_Q_CAMERA_MID = 7, V850FAKE_Q_USBUPDT_MID = 8,
    V850FAKE_Q_BT_MID = 9, V850FAKE_Q_AAP_MID = 10, V850FAKE_Q_TSI_MID = 11,
    V850FAKE_Q_SYSMGR_MID = 12, V850FAKE_Q_NAVI_QUEUE = 13, V850FAKE_Q_XM_DATA_MID = 14,
    V850FAKE_Q_BROWSER_QUE = 15, V850FAKE_Q_WIFI_MID = 16, V850FAKE_Q_NAVI_SPEED = 17,
    V850FAKE_Q_V850_PROXY_MID = 18,
};

/*
 * V850-side module addresses: the src of every V850->QNX frame HMI_AL handles
 * and the dst of QNX->V850 "passthrough" frames (v850fake_routes[]). Names come
 * from the HMI_AL source file named in each handler's log strings; "UNK" ones have
 * no identifying string yet.
 */
enum V850FakeModAddr {
    V850FAKE_MOD_UNK07 = 0x07,  /* unnamed */
    V850FAKE_MOD_AUDIO = 0x11,  /* audio_module.cpp handlers (adjacent to HandleAudioSrcChangeMsg) */
    V850FAKE_MOD_UNK12 = 0x12,  /* handlers near hmi_proxy_module.cpp; unnamed */
    V850FAKE_MOD_UNK3A = 0x3a,  /* unnamed */
    V850FAKE_MOD_HMI = 0x51,  /* hmi_proxy_module.cpp: keys, calibration, dimming, EDI, audio src */
    V850FAKE_MOD_RVC = 0x5c,  /* RVC_module.cpp rear-vision camera */
    V850FAKE_MOD_TUNER = 0x60,  /* tuner_module.cpp */
    V850FAKE_MOD_CD = 0x61,  /* CD_Module.cpp / media */
    V850FAKE_MOD_UNK82 = 0x82,  /* unnamed; 0xb5 handler logs "DeviceType" */
    V850FAKE_MOD_CAL = 0xa0,  /* CAL / GMLAN pid diag (v850fake_mod_cal.c) */
    V850FAKE_MOD_DAB = 0xc4,  /* DAB station list */
    V850FAKE_MOD_XM = 0xcf,  /* XM_module.cpp */
    V850FAKE_MOD_UNKE0 = 0xe0,  /* unnamed */
    V850FAKE_MOD_UNKE2 = 0xe2,  /* config/vehicle status (0x07 HandleConfigStatusMessage, 0xea/0xe9/0xe5/0xec...) */
    V850FAKE_MOD_SECURITY = 0xeb,  /* security_module.cpp: HandleSecurityMessage (theft lock state) */
};

/*
 * HMI_AL inbound handler table, one X() per entry:
 *   X(index, src (V850FakeModAddr), opcode, ENUM_NAME, handler address in elf_0x200ab800, "meaning")
 */
#define V850FAKE_INBOUND_LIST(X) \
    X(0, V850FAKE_MOD_AUDIO, 0x05, AUDIO_OP05, 0x18e5cc, "unnamed handler") \
    X(1, V850FAKE_MOD_AUDIO, 0x0c, AUDIO_OP0C, 0x18e720, "unnamed handler") \
    X(2, V850FAKE_MOD_HMI, 0xef, HMI_AUDIO_SRC_CHANGE, 0x18e310, "HandleAudioSrcChangeMsg: data[0]==1 -> speech source change playing (HMI event 0x174), else failed (0x173)") \
    X(3, V850FAKE_MOD_DAB, 0xa7, DAB_OPA7, 0x1211d4, "unnamed handler") \
    X(4, V850FAKE_MOD_HMI, 0x09, HMI_OP09, 0x110b3c, "unnamed handler") \
    X(5, V850FAKE_MOD_HMI, 0x8a, HMI_KEY_STATUS, 0x196bc8, "hmi_proxy_module: 'Key =%d Status = %d' hard-key event") \
    X(6, V850FAKE_MOD_HMI, 0xe2, HMI_OPE2, 0x183234, "unnamed handler") \
    X(7, V850FAKE_MOD_HMI, 0x65, HMI_OP65, 0x139c64, "unnamed handler") \
    X(8, V850FAKE_MOD_UNK3A, 0x67, UNK3A_OP67, 0x139c50, "unnamed handler") \
    X(9, V850FAKE_MOD_HMI, 0xa4, HMI_OPA4, 0x19d468, "unnamed handler") \
    X(10, V850FAKE_MOD_HMI, 0xe7, HMI_OPE7, 0x117520, "unnamed handler") \
    X(11, V850FAKE_MOD_HMI, 0x8b, HMI_OP8B, 0x196d78, "unnamed handler") \
    X(12, V850FAKE_MOD_HMI, 0x8f, HMI_OP8F, 0x196ee0, "unnamed handler") \
    X(13, V850FAKE_MOD_UNKE0, 0xbb, UNKE0_OPBB, 0x13a470, "unnamed handler") \
    X(14, V850FAKE_MOD_UNK12, 0x55, UNK12_OP55, 0x198ee0, "unnamed handler") \
    X(15, V850FAKE_MOD_UNK82, 0xbc, UNK82_OPBC, 0x17356c, "unnamed handler") \
    X(16, V850FAKE_MOD_UNK07, 0x04, UNK07_OP04, 0x172794, "unnamed handler") \
    X(17, V850FAKE_MOD_SECURITY, 0xbd, SECURITY_STATUS, 0x19d5e8, "HandleSecurityMessage: data[0]==8 -> unlocked (DP 0x1c00006e=1); any other value -> locked screen (DP 0x1c00006e=0, DP 0x35000000=mapped state)") \
    X(18, V850FAKE_MOD_UNKE2, 0xee, UNKE2_OPEE, 0x18263c, "unnamed handler") \
    X(19, V850FAKE_MOD_CD, 0xb4, CD_OPB4, 0x115cfc, "unnamed handler") \
    X(20, V850FAKE_MOD_CD, 0xbf, CD_OPBF, 0x115e28, "unnamed handler") \
    X(21, V850FAKE_MOD_TUNER, 0xb3, TUNER_OPB3, 0x19dedc, "unnamed handler") \
    X(22, V850FAKE_MOD_XM, 0xa8, XM_XM_STATUS, 0x18c888, "HandleXMStatusMessage: PriScrInfoReq/SID") \
    X(23, V850FAKE_MOD_XM, 0x84, XM_OP84, 0x18c2c8, "unnamed handler") \
    X(24, V850FAKE_MOD_XM, 0xcc, XM_OPCC, 0x18bf5c, "unnamed handler") \
    X(25, V850FAKE_MOD_XM, 0x83, XM_OP83, 0x18be44, "unnamed handler") \
    X(26, V850FAKE_MOD_TUNER, 0xb6, TUNER_OPB6, 0x19f9f4, "unnamed handler") \
    /* idx 27: duplicate (src,op) V850FAKE_MOD_TUNER/0xb3, same handler -- omitted */ \
    X(28, V850FAKE_MOD_HMI, 0xb7, HMI_OPB7, 0x19d8ec, "unnamed handler") \
    X(29, V850FAKE_MOD_TUNER, 0xb0, TUNER_TUNER_FREQ, 0x1a006c, "tuner_module: general/FM frequency (BCD) + step") \
    X(30, V850FAKE_MOD_TUNER, 0xb2, TUNER_TUNER_EVENT, 0x19dff4, "tuner_module: 'Event %d Received from Tuner' (seek/AS cancelled...)") \
    X(31, V850FAKE_MOD_UNKE2, 0xea, UNKE2_OPEA, 0x121714, "unnamed handler") \
    X(32, V850FAKE_MOD_UNKE2, 0xe9, UNKE2_OPE9, 0x1801c0, "unnamed handler") \
    X(33, V850FAKE_MOD_UNKE2, 0xe5, UNKE2_OPE5, 0x11118c, "unnamed handler") \
    X(34, V850FAKE_MOD_UNKE2, 0x07, UNKE2_OP07, 0x1175e0, "unnamed handler") \
    X(35, V850FAKE_MOD_TUNER, 0xc5, TUNER_OPC5, 0x18292c, "unnamed handler") \
    X(36, V850FAKE_MOD_RVC, 0x75, RVC_RVC_PA_OVERLAY, 0x178ef4, "HandleRVSPAOverlayMessage: steering-wheel angle, guideline path") \
    X(37, V850FAKE_MOD_RVC, 0x72, RVC_RVC_CONFIG, 0x176b3c, "HandleRVSConfigMessage: camera/zones/guidelines available+enabled") \
    X(38, V850FAKE_MOD_RVC, 0x70, RVC_RVC_STATUS, 0x179354, "HandleRVSStatusMessage: RVC Status, EDI/RVC brightness") \
    X(39, V850FAKE_MOD_AUDIO, 0x01, AUDIO_OP01, 0x18e51c, "unnamed handler") \
    X(40, V850FAKE_MOD_AUDIO, 0x03, AUDIO_OP03, 0x18e46c, "unnamed handler") \
    X(41, V850FAKE_MOD_UNK12, 0x23, UNK12_OP23, 0x198904, "unnamed handler") \
    X(42, V850FAKE_MOD_UNK12, 0x28, UNK12_OP28, 0x1987e8, "unnamed handler") \
    X(43, V850FAKE_MOD_UNK12, 0x20, UNK12_OP20, 0x1989c8, "unnamed handler") \
    X(44, V850FAKE_MOD_CAL, 0x57, CAL_GMLAN_PID_DIAG, 0x12e5d4, "HandleGM_LanPidMsg: GM status VrStarted/command id") \
    X(45, V850FAKE_MOD_AUDIO, 0x5b, AUDIO_OP5B, 0x12d950, "unnamed handler") \
    X(46, V850FAKE_MOD_CAL, 0x5d, CAL_OP5D, 0x12d8a0, "unnamed handler") \
    X(47, V850FAKE_MOD_CD, 0xb5, CD_OPB5, 0x1143e4, "unnamed handler") \
    X(48, V850FAKE_MOD_TUNER, 0xb5, TUNER_OPB5, 0x1a068c, "unnamed handler") \
    X(49, V850FAKE_MOD_TUNER, 0xcf, TUNER_OPCF, 0x19e82c, "unnamed handler") \
    X(50, V850FAKE_MOD_XM, 0xb5, XM_OPB5, 0x1a068c, "unnamed handler") \
    X(51, V850FAKE_MOD_DAB, 0xb5, DAB_DAB_STATION_LIST, 0x11fa50, "HMI_DAB_STATION_RECORD_UPDATE station list records") \
    X(52, V850FAKE_MOD_UNK82, 0xb5, UNK82_OPB5, 0x170eec, "unnamed handler") \
    X(53, V850FAKE_MOD_UNKE2, 0xec, UNKE2_OPEC, 0x117424, "unnamed handler") \
    X(54, V850FAKE_MOD_HMI, 0xec, HMI_CALIBRATION_STATUS, 0x196a54, "HandleCalibrationMessage: data[0]==0x0a -> DP_ID_GLOBAL_BATTERY_DISCONNECTED_INT") \
    X(55, V850FAKE_MOD_CD, 0xec, CD_CD_REGION_ERROR, 0x115350, "CD_Module: Region Code Error") \
    X(56, V850FAKE_MOD_HMI, 0xd2, HMI_OPD2, 0x1140d4, "unnamed handler") \
    X(57, V850FAKE_MOD_CAL, 0xec, CAL_OPEC, 0x182c64, "unnamed handler") \
    X(58, V850FAKE_MOD_HMI, 0xe1, HMI_NAV_DIMMING, 0x10dcf4, "HandleNAVDimmingInfo: tDimmingInfo night status (0=day,1=night); also AQA image-path (/images/OpelDay|Night) for brand 9/0xe/0x10/0x11") \
    X(59, V850FAKE_MOD_UNKE2, 0xc3, UNKE2_OPC3, 0x1773d0, "unnamed handler") \
    X(60, V850FAKE_MOD_HMI, 0xd3, HMI_EDI_READY, 0x176e9c, "HandleEDIReadyEvent: EDI sessionID / confirmation from v850")

/* One enumerator per inbound (src,opcode): V850FAKE_IN_<MODULE>_<NAME> = opcode. Opcodes
 * are only unique per source, so use v850fake_inbound_find() for lookup by pair. */
enum V850FakeInboundOp {
#define V850FAKE_X_ENUM(i, src, op, name, h, desc) V850FAKE_IN_##name = op,
    V850FAKE_INBOUND_LIST(V850FAKE_X_ENUM)
#undef V850FAKE_X_ENUM
};

struct V850FakeInboundEntry {
    uint8_t src;
    uint8_t opcode;
    uint32_t handler;      /* HMI_AL function address */
    const char *name;
    const char *desc;
};

/* Defined in v850fake.c from V850FAKE_INBOUND_LIST. */
extern const struct V850FakeInboundEntry v850fake_inbound_table[];
extern const size_t v850fake_inbound_count;

static inline const struct V850FakeInboundEntry *
v850fake_inbound_find(uint8_t src, uint8_t opcode)
{
    size_t i;

    for (i = 0; i < v850fake_inbound_count; i++) {
        if (v850fake_inbound_table[i].src == src &&
            v850fake_inbound_table[i].opcode == opcode) {
            return &v850fake_inbound_table[i];
        }
    }
    return NULL;
}

/* ---- Decoded payloads (data[] after the 4-byte header) ---- */

/* HMI/0xef: audio source change result. */
struct V850FakeInAudioSrcChange {
    uint8_t playing;  /* 1 = speech source change playing (HMI event 0x174), else failed (0x173) */
} QEMU_PACKED;

/* HMI/0xe1: navigation dimming info. */
struct V850FakeInNavDimming {
    uint8_t night;    /* 0 = day, 1 = night */
} QEMU_PACKED;

/*
 * HMI_AL unpacks every inbound frame with generated sequential readers: byte i of
 * the frame is copied to the next struct field in order (FUN_001b5628 = 1 byte,
 * 1b56a8 = 2 bytes, 1b5664 = N bytes, no endian swap), the first four being
 * [src][dst][opcode][len]. So a payload is the concatenation of its fields below.
 */

/*
 * GM vehicle brand / variant id (EHMIVehicleBrandAnimationType in HMI_AL). One value, three
 * consumers, recovered 2026-12-09:
 *  - AQA config frame (V850 opcode 0x7e, data[13]; FUN_0007a428 fills it from the one-shot
 *    0x11e1 value or ROM byte 0xfd010) -> AQA -> HMI_AL, logged as "vehicleBrand: %d".
 *  - HMI_AL AQA_module.cpp GetBrandString (FUN_0010d4d4), a switch over the values below that
 *    returns the brand's resource-path component (e.g. "/Volt").
 *  - MM_AnimationServiceUnified static map (FUN_00107158, 91 entries) from this value to the
 *    welcome clip /fs/resources/anim/welcome_*.so; values with no entry use welcome_Chevy_MyLink.
 *    (Keys 49..56 are clip-only types: 50 Opel, 51 OPC, 52 Vauxhall, 53 VXR, 54..56 ECR Buick/GMC/
 *    Chevy; 57+ are hybrid-bar and power-flow clips, not welcome animations.)
 * 0xa/0xc/0x1a/0x1c all return the "/Volt" brand string; 0x1b/0x1d return "/Ampera".
 */
enum V850FakeVehicleBrand {
    V850FAKE_BRAND_NONE            = 0,    /* default */
    V850FAKE_BRAND_BUICK           = 1,    /* welcome_Buick_Intellink */
    V850FAKE_BRAND_CADILLAC        = 2,    /* no clip entry -> welcome_Chevy_MyLink */
    V850FAKE_BRAND_CHEVY           = 3,    /* welcome_Chevy_MyLink */
    V850FAKE_BRAND_DAEWOO          = 4,
    V850FAKE_BRAND_GMC             = 5,    /* welcome_GMC_Intellink */
    V850FAKE_BRAND_HOLDEN          = 6,    /* welcome_Holden_Blue_MyLink */
    V850FAKE_BRAND_HUMMER          = 7,
    V850FAKE_BRAND_ISUZU           = 8,
    V850FAKE_BRAND_OPEL_DAY        = 9,    /* welcome_OPEL */
    V850FAKE_BRAND_VOLT_EU_LHD     = 10,   /* welcome_VoltEULHDrive */
    V850FAKE_BRAND_SAAB            = 11,
    V850FAKE_BRAND_VOLT_EU_RHD     = 12,   /* welcome_VoltEURHDrive */
    V850FAKE_BRAND_SUZUKI          = 13,
    V850FAKE_BRAND_VAUXHALL        = 14,   /* welcome_VAUXHALL */
    V850FAKE_BRAND_HYBRID          = 15,
    V850FAKE_BRAND_OPEL_PERFORMANCE_CENTER = 16,  /* welcome_OPC */
    V850FAKE_BRAND_VAUXHALL_RACING_VXR     = 17,  /* welcome_VAUXHALL_VXR */
    V850FAKE_BRAND_SAAB_HARMAN     = 18,
    V850FAKE_BRAND_ECO_VEHICLE     = 19,
    V850FAKE_BRAND_SAAB_BOSE       = 20,
    V850FAKE_BRAND_SGM_BUICK       = 21,   /* welcome_SGM_BUICK */
    V850FAKE_BRAND_TZONE           = 22,
    V850FAKE_BRAND_GMC_DENALI      = 23,   /* welcome_GMC_Intellink */
    V850FAKE_BRAND_OPEN_GSI        = 24,
    V850FAKE_BRAND_ALPHEON         = 25,
    V850FAKE_BRAND_VOLT_LHD        = 26,   /* welcome_ChevyVoltLHDrive (US 2013 Volt) */
    V850FAKE_BRAND_AMPERA_LEFT     = 27,   /* welcome_ChevyAmperaLeft */
    V850FAKE_BRAND_VOLT_RHD        = 28,   /* welcome_ChevyVoltRHDrive */
    V850FAKE_BRAND_AMPERA_RIGHT    = 29,   /* welcome_ChevyAmperaRight */
    V850FAKE_BRAND_BUICK_GS        = 30,   /* welcome_BuickGS */
    V850FAKE_BRAND_RESERVED1       = 31,
    V850FAKE_BRAND_GMC_BASE_T900   = 32,   /* welcome_GMC_Intellink */
    V850FAKE_BRAND_GMC_DENALI_T900 = 33,   /* welcome_GMC_Intellink */
    V850FAKE_BRAND_HOLDEN_SPORTS   = 34,   /* welcome_Holden_Sports_Red */
    V850FAKE_BRAND_HOLDEN_PRESTIGE = 35,   /* welcome_Holden_Wreath_MyLink */
    V850FAKE_BRAND_HOLDEN_HSV      = 36,   /* welcome_Holden_HSV_Red */
    /* 37..48: Reserved2..Reserved13 */
    V850FAKE_BRAND_BUICK_BAS_PLUS  = 49,   /* welcome_Buick_Intellink */
};

/*
 * SECURITY/0xbd: theft-lock state; the HMI draws a full-screen status page for it.
 * HandleSecurityMessage (FUN_0019d5e8) maps data[0]: 8 -> DP 0x1c00006e=1 (no DP 0x35000000),
 * everything else -> DP 0x1c00006e=0 and DP 0x35000000 = {2:0, 3:3, 4:3, 5:2, 6:2, 7:2,
 * other:1}. Observed on screen (2026-12-08): 0, 1 and 9+ "Locked" (also what an all-zero
 * payload does!), 2 "No VIN", 8 "CALIBRATE", 3..7 plain black (no lock page). With no
 * security message at all the HMI stays on its initial black frame, so DO NOT push this
 * message unless deliberately testing the lock pages.
 */
/* Ignition state byte of HMI/0xe7 (V850 FUN_0009c060 <- events 0x1300/1301/1317/1315/1313). */
enum V850FakeIgnition {
    V850FAKE_IGN_OFF = 0,
    V850FAKE_IGN_OFF_SEQUENCE_DONE = 1,
    V850FAKE_IGN_ACCESSORY = 2,
    V850FAKE_IGN_RUN = 3,
    V850FAKE_IGN_CRANK = 4,
};

enum V850FakeSecurityState {
    V850FAKE_SECURITY_LOCKED = 1,   /* also 0 and 9+ */
    V850FAKE_SECURITY_NO_VIN = 2,
    V850FAKE_SECURITY_VALET = 3,    /* shows the 'Valet Mode' label (DP 0x35000000 = 3); 4 too */
    V850FAKE_SECURITY_NORMAL = 7,   /* verified 2026-12-09: normal HMI (DP 0x35000000 = 2); 5, 6 same mapping */
    V850FAKE_SECURITY_CALIBRATE = 8, /* shows a 'CALIBRATE' screen (not 'unlocked', despite the decompile) */
};
struct V850FakeInSecurityStatus {
    uint8_t state;
} QEMU_PACKED;

/* HMI/0xec: calibration/status report; data[0] selects the layout. type 0x0a is the
 * one HandleCalibrationMessage acts on (DP_ID_GLOBAL_BATTERY_DISCONNECTED_INT). */
#define V850FAKE_CAL_TYPE_BATTERY 0x0a
struct V850FakeInCalibrationStatus {
    uint8_t type;                  /* 0x0a */
    uint8_t unused[11];            /* unpacked into the struct but not used by the handler */
    uint8_t battery_disconnected;  /* 0 = battery connected */
    uint8_t spare;
} QEMU_PACKED;                     /* 14 bytes */

/* TUNER/0xb0: tuner status (tuner_module.cpp, FUN_001a006c). Field roles are from the
 * handler's use of the unpacked struct; those not listed are copied but unused. */
struct V850FakeInTunerStatus {
    uint8_t mode;          /* 0 or 1 (local_b8): selects the DP update path */
    uint8_t freq_bcd_hi;   /* frequency = BCD(hi)*100 + BCD(lo), e.g. FM 101.1 -> 0x10,0x11 */
    uint8_t freq_bcd_lo;
    uint8_t d3_4[2];
    uint8_t d5, d6;
    uint8_t d7;            /* -> DP 0x4c00001c/1d (list index) */
    uint8_t d8;
    uint8_t status;        /* switch(): 0 -> DP 0x19000027=1, 4 -> DP 0x19000003=d10, ... */
    uint8_t d10;
    uint8_t d11;           /* band/preset byte */
    char    station_name[8]; /* "WXYZ    " style PS name; empty -> no name */
    uint8_t d20_23[4];
    uint8_t d24;
    uint8_t add_10000;     /* ==1 adds 10000 to the decoded frequency (AM/other band) */
    uint8_t d26, d27;
} QEMU_PACKED;             /* 28 bytes */

/*
 * V850FAKE_MOD_UNKE2 / 0x07 = HandleConfigStatusMessage (huge handler, FUN_001175e0):
 * header {count, b1, b2} followed by `count` records, each a 3-byte {type, b9, b10} prefix
 * and a per-type body. Only type 1 (vehicle/radio config status; writes DP 0xa0000xx/0xe0000xx/
 * 0x1c0001xx/0x2c0000xx ...) is described: 75 bytes in total. Byte roles are named after the
 * unpacked struct offset the handler reads them from (record base + offset). A field of 0xff in
 * f0c[0]/f0c[1] means "unavailable" (DP 0xa00002e / 0xa000024 = 0).
 */
struct V850FakeInConfigStatusHdr {
    uint8_t count;
    uint8_t b1, b2;
} QEMU_PACKED;

struct V850FakeInConfigRecord1 {
    uint8_t type;        /* 1 */
    uint8_t b9, b10;
    uint8_t f0c[8];      /* +0x0c..+0x13: [0]=DP 0xa00001c (0xff=n/a), [1]=DP 0xa000025 (0xff=n/a), [2]=DP 0x4c000005, [5]=flag bits, [6]=DP 0xa00002b, [7]=DP 0xa00001e */
    uint8_t f14[4];      /* +0x14..+0x17: [0] switch 0..3 -> DP 0xa00001f/0xa000023, [1]=DP 0xa000022, [2]=DP 0xa000021, [3]=DP 0xa000020 */
    uint8_t f18[3];      /* +0x18..+0x1a: [0]=DP 0xe00001f, [2]=DP 0x1c000137 */
    uint8_t f1b[8];      /* +0x1b,0x1c,0x1d,0x1e,0x1f,0x20,0x22,0x21: [1]=DP 0x1c00013b (+0x1c) */
    uint8_t f23, f24;
    uint8_t f25[42];     /* +0x25..+0x4e */
    uint8_t f4f[5];      /* +0x4f..+0x53: [0]=DP 0xa000015, [1]=DP 0xa000016, [2]=DP 0xa000027, [4]=DP 0xc00000e */
} QEMU_PACKED;           /* 75 bytes */

struct V850FakeInConfigStatus1 {
    struct V850FakeInConfigStatusHdr hdr;
    struct V850FakeInConfigRecord1 rec;
} QEMU_PACKED;           /* 78 bytes */

QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInConfigRecord1) != 75);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInConfigStatus1) != 78);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInAudioSrcChange) != 1);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInNavDimming) != 1);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInSecurityStatus) != 1);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInCalibrationStatus) != 14);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInTunerStatus) != 28);

/* ======================================================================================
 * Hard keys, rotary encoders and steering-wheel keys (V850 -> HMI_AL), 2026-12-09
 * (control-panel work; see v850fake_mod_keys.c / v850fake_input.c / panel/README.md).
 *
 * Evidence for everything below (V850 firmware = scratchpad v850/full.c decompile of fw.bin,
 * HMI_AL = elf_0x200ab800 decompiled with pyghidra; V850 .rodata is at file offset
 * address - 0x17200, e.g. key table 0x10f65c -> file 0xf845c):
 *
 *  Hard-key frame, HMI_AL idx 5 (src 0x51, op 0x8a, handler 0x196bc8, "Key =%d Status = %d"):
 *      51 52 8a 04 [report=1] [dev] [code] [state]
 *    Built by V850 FUN_00099632(dev, {code, state}) at 0x99632 (header store at 0x996xx:
 *    0x51,0x52,0x8a, len 4, data = 1, dev, code, state), called for faceplate keys (dev 1)
 *    from FUN_0009980e (hold timeout) / the matrix scanner FUN_00099ab8 -> FUN_00099a3a
 *    (key state array at gp-0x4708) and for steering-wheel keys (dev 3) from FUN_000d87ba
 *    (SWC state at gp-0x279c).  Other senders: FUN_000992cc/FUN_000993ec (state fixed 1,
 *    code = ROM index table 0x10f65c) and FUN_000a61a6 (dev 2, codes 0x29/0x2b state 4 for
 *    events 0x11da/0x11e0; FUN_000b9be6 sends 0x5b down+up on power event 0x2510).
 *    HMI_AL FUN_00196bc8: data[1] (dev) must be 1, 2 or 3 (dev 2 additionally drops raw state
 *    3); code (data[2]) is translated by FUN_00196884 (table at 0x1ed978, 0x66 entries for
 *    codes 4..0x69, 0 = ignored, see V850FakeHmiKeyToGuiId[] in v850fake_mod_keys.c) to the GUI
 *    key id, state (data[3]) by FUN_001968b8 (table 0x1edb10): raw 1 -> GUI 1, raw 2 -> 0,
 *    raw 3 -> -1 (dropped), raw 4 -> 1.  The pair goes to MessageBoxGui::sendGuiKeyEvent
 *    via FUN_001a4504.  So: GUI status 0 = key down, 1 = key up; the GUI times long presses
 *    itself (the V850's state 3 "held" frame never reaches the GUI).
 *    V850 state machine (FUN_00099a3a, FUN_0009988c, FUN_0009980e): press -> state 2 (DOWN);
 *    if the key has a hold threshold (ROM table 0x10fcf4, V850FakeKeyHoldMs below) and stays
 *    down that long (ms, 1 tick = 1 ms: stuck-key cut-off at 12000) -> state 3 (HOLD);
 *    release -> state 1 (UP) or, if state 3 was reached, state 4 (UP_AFTER_HOLD).
 *
 *  Rotary frame, HMI_AL idx 11 (src 0x51, op 0x8b, handler 0x196d78, "Rotate Key =%d Offset=%d"):
 *      51 52 8b 02 [encoder] [offset]
 *    Built by V850 FUN_000995c4 (clockwise, delta < 0x80, table 0x10f9cc) / FUN_00099556
 *    (counter-clockwise, delta >= 0x80, table 0x10f9fc) called from FUN_00099ab8 for matrix
 *    groups >= 7.  Both tables list the same four encoder ids {1,2,6,3}; the offset byte is
 *    the signed detent count.  HMI_AL FUN_00196d78 maps the encoder id with FUN_00196824
 *    (table 0x1ed968, ids 0..6 -> GUI rotary id {0,3,5,4,0,0,4}) and calls
 *    MessageBoxGui::sendGuiRotaryEvent(id, offset(signed char), 1) (FUN_001a57e8).
 *
 *  Touch frame (NOT a V850 frame, for reference): 51 52 8f 0a ... is emitted by SS_TSI from
 *    the P17 touch controller (HMI_AL idx 12, FUN_00196ee0 -> sendGuiTSIEvent).  The two
 *    coordinate bytes are scaled to 800x480 by HMI_AL.
 *
 *  Steering-wheel key index -> code, V850 FUN_000d88c0 (index 0..6 = decoded SWC resistor
 *    ladder/LIN button): 0->0x39, 1->0x3a (only when DAT_000fe01b==1 and mode==6, i.e. in
 *    a media source), 2->0x4d, 3->0x44, 4->0x4e, 5->0x0e, 6->0x0f.
 *
 *  What is NOT known: which faceplate button produces which code.  The matrix-bit -> code
 *    map (48 bytes) is read from the V850's EEPROM item 0x3f (FUN_0007d70c, 48 bytes at
 *    EEPROM offset 0xbe8 per the item table at 0x10a96a) and has no ROM default, and no
 *    string in HMI_AL/HMI (the GUI) names a key.  The names given to codes below are
 *    therefore marked V850FAKE_KEYCONF_GUESS in v850fake_mod_keys.c and must be confirmed on
 *    the running GUI (panel "raw code" probe).  Only the frame layout, state semantics, SWC
 *    codes and hold thresholds are firm.
 * ====================================================================================== */

/* Byte 1 of the 0x8a frame (HMI_AL accepts 1..3 only). */
enum V850FakeKeyDev {
    V850FAKE_KEYDEV_FACEPLATE = 1,   /* FUN_00099632(1,...) from the matrix scanner */
    V850FAKE_KEYDEV_OTHER = 2,       /* FUN_000a61a6: events 0x11da/0x11e0 (codes 0x29/0x2b, state 4) */
    V850FAKE_KEYDEV_STEERING = 3,    /* FUN_00099632(3,...) from the SWC module (FUN_000d87ba) */
};

/* Byte 3 of the 0x8a frame (V850 FUN_00099a3a / FUN_0009988c). */
enum V850FakeKeyState {
    V850FAKE_KEYSTATE_UP = 1,            /* released before the hold threshold -> GUI status 1 */
    V850FAKE_KEYSTATE_DOWN = 2,          /* pressed -> GUI status 0 */
    V850FAKE_KEYSTATE_HOLD = 3,          /* hold threshold reached; HMI_AL drops it */
    V850FAKE_KEYSTATE_UP_AFTER_HOLD = 4, /* released after HOLD -> GUI status 1 */
};

/* HMI key codes (byte 2 of the 0x8a frame).  Valid range 4..0x69; HMI_AL ignores codes whose
 * GUI id is 0.  SWC_* are firm (FUN_000d88c0); the rest are best-guess placeholders. */
enum V850FakeKeyCode {
    /* steering wheel, firm */
    V850FAKE_KEY_SWC_VOL_UP_GUESS = 0x0e,  /* swc idx 5; GUI 13 = SEEK+ (same code as the faceplate SEEK+) */
    V850FAKE_KEY_SWC_VOL_DOWN_GUESS = 0x0f,/* swc idx 6; GUI 12 */
    V850FAKE_KEY_SWC_SEEK_A = 0x39,        /* swc idx 0, media source only; GUI 46 */
    V850FAKE_KEY_SWC_SEEK_B = 0x3a,        /* swc idx 1, media source only; GUI 45 */
    V850FAKE_KEY_SWC_3 = 0x44,             /* swc idx 3; GUI 49 */
    V850FAKE_KEY_SWC_2 = 0x4d,             /* swc idx 2 (always sent, wake key); GUI 2 */
    V850FAKE_KEY_SWC_4 = 0x4e,             /* swc idx 4; GUI 1 */

    /* faceplate: decoded from the GUI key table (Gui::onGuiKeyEvent 0x13df10, table 0x125d884;
     * scratchpad prox/gui_keymap_notes.md), 2026-12-09.  Code = index+4 of hmi_key_to_gui. */
    V850FAKE_KEY_CONFIG = 0x0a,            /* GUI 20 */
    V850FAKE_KEY_INFO = 0x0b,              /* GUI 23 */
    V850FAKE_KEY_SEEK_UP = 0x0e,           /* GUI 13 (same code as swc vol-up above: SEEK+) */
    V850FAKE_KEY_SEEK_DOWN = 0x0f,         /* GUI 12 */
    V850FAKE_KEY_BACK = 0x15,              /* GUI 11 */
    V850FAKE_KEY_PHONE = 0x1d,             /* GUI 21 */
    V850FAKE_KEY_EJECT = 0x24,             /* GUI 26, CDEject */
    V850FAKE_KEY_MUTE = 0x27,              /* GUI 62 */
    V850FAKE_KEY_AS = 0x3d,                /* GUI 25 */
    V850FAKE_KEY_POWER = 0x4d,             /* GUI 2, TogglePower (VOL/PWR push) */
    V850FAKE_KEY_TUNE_PUSH = 0x4e,         /* GUI 1, "select" */
    V850FAKE_KEY_PLAY_PAUSE = 0x4f,        /* GUI 28 */
    V850FAKE_KEY_TONE = 0x5c,              /* GUI 22 */
    V850FAKE_KEY_FAV = 0x5d,               /* GUI 27 */
    V850FAKE_KEY_TP = 0x45,                /* GUI 50: opens Configuration > Time and Date (user: the TP button does this); the real TP function GUI 24 = code 0x60 FmToggleTP */
    V850FAKE_KEY_ECO = 0x67,               /* GUI 54 */
    V850FAKE_KEY_HOME = 0x68,              /* GUI 61 */
    V850FAKE_KEY_SOURCE = 0x69,            /* GUI 60 */
    /* climate keys have NO GUI key id (HVAC state reaches HMI_AL as status events, not 0x8a
     * frames); code 0x42 is dropped by HMI_AL (GUI id 0), so the panel buttons are inert. */
    V850FAKE_KEY_NOP = 0x42,
    V850FAKE_KEY_TEMP_L_UP = 0x42, V850FAKE_KEY_TEMP_L_DOWN = 0x42,
    V850FAKE_KEY_TEMP_R_UP = 0x42, V850FAKE_KEY_TEMP_R_DOWN = 0x42,
    V850FAKE_KEY_FAN_UP = 0x42, V850FAKE_KEY_FAN_DOWN = 0x42,
    V850FAKE_KEY_AUTO = 0x42, V850FAKE_KEY_CLIMATE = 0x42,
    V850FAKE_KEY_DEFROST_FRONT = 0x42, V850FAKE_KEY_DEFROST_REAR = 0x42,
    V850FAKE_KEY_SEAT_L = 0x42, V850FAKE_KEY_SEAT_R = 0x42,
    V850FAKE_KEY_DIAG = 0x5b,              /* VERIFIED on the VM (2026-12-09): opens 'Diagnostics Mode Main Menu' (GUI id 51); V850 FUN_000b9be6 also sends 0x5b down+up on power event 0x2510 */
};

/* Encoder ids of the 0x8b frame (tables 0x10f9cc/0x10f9fc) and the GUI rotary id HMI_AL gives them. */
enum V850FakeEncoder {
    V850FAKE_ENC_1 = 1,   /* -> GUI rotary 3 */
    V850FAKE_ENC_2 = 2,   /* -> GUI rotary 5 */
    V850FAKE_ENC_3 = 3,   /* -> GUI rotary 4 */
    V850FAKE_ENC_6 = 6,   /* -> GUI rotary 4 */
};

/* Payload of 51 52 8a (HMI_KEY_STATUS). */
struct V850FakeInKeyStatus {
    uint8_t report;       /* always 1 (unused by HMI_AL) */
    uint8_t dev;          /* enum V850FakeKeyDev */
    uint8_t code;         /* enum V850FakeKeyCode / raw 4..0x69 */
    uint8_t state;        /* enum V850FakeKeyState */
} QEMU_PACKED;

/* Payload of 51 52 8b (HMI_OP8B). */
struct V850FakeInRotary {
    uint8_t encoder;      /* enum V850FakeEncoder */
    int8_t offset;        /* signed detent count, >0 clockwise */
} QEMU_PACKED;

QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInKeyStatus) != 4);
QEMU_BUILD_BUG_ON(sizeof(struct V850FakeInRotary) != 2);

#endif /* V850FAKE_VOCAB_H */
