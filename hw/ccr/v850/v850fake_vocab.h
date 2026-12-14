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
 * Hard keys, rotary encoders and steering-wheel keys (V850 -> HMI_AL), 2026-12-09,
 * corrected 2026-12-14 after a key-code audit of the V850 and HMI_AL decompiles.
 *
 * ADDRESSES: every V850 function address below is a RUNTIME address.  84009432.bin is laid
 * out by its header as runtime 0x007000/0xf00 <- file 0, 0x00e000/0xe8f00 <- file 0xf00 and
 * 0x101000/0x6eff0 <- file 0xe9e00, so code addresses = old FILE offsets + 0xd100 (the
 * first version of this comment, 2026-12-09, quoted file offsets: old FUN_00099632 is
 * FUN_000a6732, FUN_000d88c0 is FUN_000e59c0, FUN_0007d70c is FUN_0008a80c); rodata
 * addresses (tables 0x10f65c, 0x10fcf4 ...) are runtime addresses too and sit at
 * file offset address - 0x17200.  The decompile used is the one of the runtime image.
 *
 * Evidence levels used in this file and in v850fake_mod_keys.c / the socket `list`:
 *   FIRM      = the CODE -> GUI key id mapping is decoded (HMI_AL table 0x1ed978 + V850 code).
 *               Says nothing about which physical button emits that code.
 *   INFERRED  = the name of the physical faceplate button that emits the code is deduced from
 *               the GUI action, the manual and the decoded tables, but the car's button
 *               calibration block (see below) has not been read: not proven.
 *   GUESS     = placeholder name, or a code that no button of the Volt is known to emit.
 *
 *  Hard-key frame, HMI_AL idx 5 (src 0x51, op 0x8a, handler 0x196bc8, "Key =%d Status = %d"):
 *      51 52 8a 04 [report=1] [dev] [code] [state]
 *    Built by V850 FUN_000a6732(dev, key slot {code,state,...}).  Senders: the faceplate
 *    report parser FUN_000a6c50 (dev 1; FUN_000a6bb8 turns report bits into codes, state
 *    machine FUN_000a6b3a / FUN_000a698c / FUN_000a6a2a / FUN_000a690e), FUN_00117a98 /
 *    FUN_001176aa (dev 2, steering wheel), FUN_000e57a0 / FUN_000e58ba (dev 3, rear panel),
 *    FUN_000a63cc / FUN_000a64ec (dev 1, state fixed 1, code from ROM table 0x10f65c),
 *    FUN_000b32a6 (dev 2, codes 0x29 / 0x2b, state 4, for internal events 0x11da / 0x11e0) and
 *    FUN_000c6ce6 (replays 0x5b down+up on event 0x2510 when the combo was pressed before
 *    the HMI was up).
 *    dev byte: 1 = faceplate, 2 = STEERING WHEEL, 3 = REAR PANEL (the 2026-12-09 version of
 *    this file had 2 and 3 the other way round).  HMI_AL FUN_00196bc8 accepts 1..3 only and
 *    does not pass dev on, so the GUI cannot tell the devices apart.  Code (data[2]) is
 *    translated by FUN_00196884 (table 0x1ed978, 0x66 entries for codes 4..0x69, 0 = ignored,
 *    see hmi_key_to_gui[] in v850fake_mod_keys.c) to the GUI key id, state (data[3]) by
 *    FUN_001968b8 (table 0x1edb10): raw 1 -> GUI 1 (up), raw 2 -> 0 (down), raw 3 -> -1
 *    (DROPPED), raw 4 -> 1 (up).  The pair goes to MessageBoxGui::sendGuiKeyEvent via
 *    FUN_001a4504.  So the GUI never sees the V850's state-3 "held" frames (nor their
 *    repeats): it times long presses itself (GUI key table 0x125d884, 60-byte rows: t1/t2/t3
 *    in ms and the short/long/hold2/repeat events).  Only a trace of the frames (HMI_AL's
 *    "HardKeyPressed ... Status = -1" lines on ser1, or the fake's own `keys:` log) shows
 *    state 3.
 *
 *  V850 key state machine (single key; combos in FUN_000a6a2a):
 *      press -> state 2 (frame sent at once).
 *      The key timer (FUN_000a68ee) counts TICKS on the active key while it is in state 2/3.
 *      Hold table 0x10fcf4 (19 x {code, w1, w2, w3, w4}, ticks, see v850fake_mod_keys.c): the
 *      scan in FUN_000a698c checks w1 first, then w2, ...; the first word that is <= the
 *      key's tick count fires state 3 (one frame per level) and a zero word ends the scan.
 *      The words are listed
 *      LAST LEVEL FIRST, so {400, 200} (keys 0x0e / 0x0f only) means: state 3 at 200 ticks
 *      after the press AND again at 400 ticks (counted from the press, both).  Every other
 *      key has one level.  The first audit text read this as "400, then +200": wrong,
 *      re-checked against the disassembly (cmp counter, w; blt next) on 2026-12-14.
 *      release -> state 1, or state 4 if state 3 was reached (FUN_000a6b3a).
 *      A key still down after 12000 ticks is cut off (FUN_000a690e): state 3 -> frame state 4,
 *      state 2 -> cleared without any frame.
 *      Wake keys (dev 1, state 2, HMI not up): 0x0b, 0x60, 0x45, 0x4d, 0x24, 0x5b raise the
 *      internal event 0x926.  EJECT (0x24) is not forwarded until the HMI is up, 0x0e/0x0f are
 *      withheld while the 6-key service-sequence detector (FUN_000a6dd6) is armed: the fake
 *      sends them unconditionally.
 *    TICK LENGTH (V850FAKE_KEY_TICK_MS): the key timers run in FUN_000a6642, called on every
 *      10th pass of FUN_0008aaaa(0), which a task (FUN_000848c0) runs once per event posted
 *      by FUN_00082cfe (not seen being called: an interrupt).  That function counts 500 and
 *      10000 of its calls (a 0.5 s and a 10 s counter if it is a 1 ms tick) and the timer
 *      setup FUN_00082d76 loads a compare value of 16000 (1 ms at 16 MHz; not proven to be
 *      the timer behind FUN_00082cfe).  The RTOS tick itself is not read from a config: 10 ms
 *      per key tick is INFERRED, but it makes the hold thresholds of the keys the GUI also
 *      long-presses agree (150 ticks = 1.5 s = GUI t1 1500 ms for AS, TONE, BACK, PHONE, and
 *      the 0x0a CONFIG 700 ticks = 7 s against the GUI's 6000 ms).  Until 2026-12-14 the
 *      fake used 1 tick = 1 ms (ten times too early).
 *
 *  Steering wheel (dev 2): FUN_00117b48 takes two 4-bit switch values from the internal event
 *    0x1c01; FUN_0011792c compares them with the SYSTEM calibration block bytes
 *    STEERING_WHEEL_CONTROL_MAP_* (0xfc053..0xfc059) and picks the code:
 *      PTT_ANSWER_CALL 0x29, VOLUME_PLUS 0x39, VOLUME_MINUS 0x3a, SOURCE 0x44, NEXT 0x22,
 *      PREVIOUS 0x23, MUTE_END_REJECT_CALL 0x2b.
 *    Hold table 0x11226c (12-byte rows {code, w1..w4 as u16}, ticks, checked in the same way,
 *    counter in FUN_0011787c): 0x29 150, 0x2b 150, 0x39 25, 0x3a 25, 0x22 75, 0x23 75,
 *    0x44 none.  Repeat (FUN_0011780e with FUN_00117766 / FUN_001177c0): while in state 3 a
 *    further state-3 frame is sent whenever (ticks - base) % period == 0: 0x22 / 0x23 base 75,
 *    period 25; 0x39 / 0x3a base 25, period = audio cal STEERING_WHEEL_CONTROL_VOLUME_SLEW_RATE
 *    (0xf9060) / 10, a value that is not in any file we have (the fake uses
 *    V850FAKE_SWC_VOL_REPEAT_TICKS, GUESS); 0x29 / 0x2b do not repeat.  A wheel key down for
 *    more than 6000 ticks is released by FUN_001176aa (frame state 4 if it was in state 3,
 *    else 1).  The real wheel sends 0x29 / 0x2b with state 4 for events 0x11da / 0x11e0 (the
 *    phone-call answer / end paths), not modelled.
 *
 *  Rear panel (dev 3), FUN_000e59c0 index 0..6 -> 0x39, 0x3a (both only when COUNTRY cal
 *    CHAUFFEUR_MODE_ENABLE, 0xfe01b, is 1), 0x4d, 0x44, 0x4e, 0x0e, 0x0f.  It has power, select
 *    and seek but no push-to-talk and no mute: a rear-seat panel, not part of the Volt's
 *    steering wheel.  Hold table 0x11704c: 0x39 200, 0x3a 200, 0x0e 200, 0x0f 200, 0x4e 200.
 *    Not modelled (dev 3 is not generated by the fake).
 *
 *  Rotary frame, HMI_AL idx 11 (src 0x51, op 0x8b, handler 0x196d78, "Rotate Key =%d Offset=%d"):
 *      51 52 8b 02 [encoder] [offset]
 *    Built by V850 FUN_000a66c4 (clockwise, delta < 0x80, table 0x10f9cc) / FUN_000a6656
 *    (counter-clockwise, delta >= 0x80, table 0x10f9fc), called from FUN_000a6bb8 for the six
 *    encoder delta bytes of the faceplate report.  Both tables list the same four encoder ids
 *    {1,2,6,3}; the offset byte is the signed detent count.  HMI_AL FUN_00196d78 maps the
 *    encoder id with FUN_00196824 (table 0x1ed968, ids 0..6 -> GUI rotary id {0,3,5,4,0,0,4})
 *    and calls MessageBoxGui::sendGuiRotaryEvent(id, offset(signed char), 1) (FUN_001a57e8).
 *
 *  Touch frame (NOT a V850 frame, for reference): 51 52 8f 0a ... is emitted by SS_TSI from
 *    the P17 touch controller (HMI_AL idx 12, FUN_00196ee0 -> sendGuiTSIEvent).  The two
 *    coordinate bytes are scaled to 800x480 by HMI_AL.
 *
 *  Which faceplate button produces which code is NOT known.  The report-bit -> code map is the
 *    BUTTON calibration block (flash 0xff000, mirrored on a real unit in
 *    /fs/rwdata/CALS/.cal_button.bin): 48 codes at 0xff010 (INFOTAINMENT_SWITCH_SETTINGS) and 6
 *    encoder ids at 0xff040 (INFOTAINMENT_ENCODER_SETTINGS), copied at init by FUN_0008a786.
 *    The block is not part of 84009432.bin.  (The V850's EEPROM items 0x3f / 0x40 replace it
 *    only on the internal event 0x11c4; the first version of this comment called them "the
 *    map, no ROM default": wrong.)  Which pad is which report bit is fixed inside the centre
 *    stack module, so the cal gives the exact set of codes the faceplate can produce.  Every
 *    faceplate name below is therefore at most INFERRED (V850FAKE_KEYCONF_INFERRED); the
 *    code -> GUI function column is decoded.  The code numbers are a GM switch enumeration: the
 *    diagnostic DID table 0x10c078 (DIDs 0xc100..0xc10a) has one bit per code.
 * ====================================================================================== */

/* Duration of one V850 key-timer tick in ms.  INFERRED (see TICK LENGTH above), not read from
 * the RTOS config. */
#define V850FAKE_KEY_TICK_MS 10

/* A key held down for more than this many ticks is cut off by the V850 (faceplate: FUN_000a690e,
 * steering wheel: 6000, FUN_00117702). */
#define V850FAKE_KEY_STUCK_TICKS_FACEPLATE 12000
#define V850FAKE_KEY_STUCK_TICKS_STEERING 6000

/* Repeat period of the volume keys 0x39/0x3a on the wheel: audio cal
 * STEERING_WHEEL_CONTROL_VOLUME_SLEW_RATE / 10, value unknown (GUESS). */
#define V850FAKE_SWC_VOL_REPEAT_TICKS 10

/* Byte 1 of the 0x8a frame (HMI_AL accepts 1..3 only). */
enum V850FakeKeyDev {
    V850FAKE_KEYDEV_FACEPLATE = 1,   /* FUN_000a6732(1,...) from the faceplate report parser FUN_000a6c50 */
    V850FAKE_KEYDEV_STEERING = 2,    /* FUN_000a6732(2,...) from FUN_00117a98; codes chosen by FUN_0011792c
                                      * from SYSTEM cal STEERING_WHEEL_CONTROL_MAP_* (0xfc053..0xfc059) */
    V850FAKE_KEYDEV_REAR = 3,        /* FUN_000a6732(3,...) from FUN_000e57a0/FUN_000e58ba; index table in
                                      * FUN_000e59c0; volume keys need COUNTRY cal CHAUFFEUR_MODE_ENABLE */
};

/* Byte 3 of the 0x8a frame (V850 FUN_000a6b3a / FUN_000a698c). */
enum V850FakeKeyState {
    V850FAKE_KEYSTATE_UP = 1,            /* released before the first hold threshold -> GUI status 1 */
    V850FAKE_KEYSTATE_DOWN = 2,          /* pressed -> GUI status 0 */
    V850FAKE_KEYSTATE_HOLD = 3,          /* a hold threshold (or a repeat) reached; HMI_AL DROPS it */
    V850FAKE_KEYSTATE_UP_AFTER_HOLD = 4, /* released after HOLD -> GUI status 1 (HMI_AL treats it like 1) */
};

/* HMI key codes (byte 2 of the 0x8a frame).  Valid range 4..0x69; HMI_AL ignores codes whose
 * GUI id is 0.  The GUI id of each code is decoded (FIRM); the comments give it ("GUI n").
 * Names of faceplate codes are INFERRED, names ending in _GUESS are placeholders. */
enum V850FakeKeyCode {
    /* steering wheel (dev 2), V850 FUN_0011792c; the SWC names are the cal's own names
     * (STEERING_WHEEL_CONTROL_MAP_<name>), so the code <-> key assignment is decoded. */
    V850FAKE_KEY_SWC_NEXT = 0x22,          /* NEXT; GUI 44 (SRC thumbwheel up: next favourite / track) */
    V850FAKE_KEY_SWC_PREV = 0x23,          /* PREVIOUS; GUI 43 (thumbwheel down) */
    V850FAKE_KEY_SWC_PTT = 0x29,           /* VOICE_PTT_ANSWER_CALL; GUI 48 (acts at release) */
    V850FAKE_KEY_SWC_MUTE_END = 0x2b,      /* MUTE_END_REJECT_CALL; GUI 47 */
    V850FAKE_KEY_SWC_VOL_UP = 0x39,        /* VOLUME_PLUS; GUI 46 */
    V850FAKE_KEY_SWC_VOL_DOWN = 0x3a,      /* VOLUME_MINUS; GUI 45 */
    V850FAKE_KEY_SWC_SRC = 0x44,           /* SOURCE (SRC press); GUI 49 */
    /* rear panel (dev 3), V850 FUN_000e59c0 idx 0..6: 0x39, 0x3a, 0x4d, 0x44, 0x4e, 0x0e, 0x0f
     * (not on the Volt; not generated by the fake) */

    /* faceplate (dev 1): code = index+4 of hmi_key_to_gui.  Codes whose key does not exist on
     * the Volt faceplate or has no meaning known are listed for documentation. */
    V850FAKE_KEY_PRESET_1_GUESS = 0x04,    /* GUI 29 .. 34: PRESET family (event names); not in the manual's Volt faceplate */
    V850FAKE_KEY_PRESET_2_GUESS = 0x05,    /*   list; hold (150 ticks) -> AL AsFMPageEntrySaved */
    V850FAKE_KEY_PRESET_3_GUESS = 0x06,
    V850FAKE_KEY_PRESET_4_GUESS = 0x07,
    V850FAKE_KEY_PRESET_5_GUESS = 0x08,
    V850FAKE_KEY_PRESET_6_GUESS = 0x09,
    V850FAKE_KEY_CONFIG = 0x0a,            /* GUI 20 -> Configuration Settings */
    V850FAKE_KEY_INFO = 0x0b,              /* GUI 23 -> Source Information (wake key) */
    V850FAKE_KEY_NOP = 0x0c,               /* GUI id 0 (HMI_AL ignores it), no hold entry: the inert code */
    V850FAKE_KEY_SEEK_UP = 0x0e,           /* GUI 13; raises the same model event (0x11a4) as SWC NEXT and TUNE-encoder +;
                                            * hold table: state 3 at 200 and again at 400 ticks */
    V850FAKE_KEY_SEEK_DOWN = 0x0f,         /* GUI 12 (0x11a6, as SWC PREV) */
    V850FAKE_KEY_BAND_FM_GUESS = 0x10,     /* GUI 9, event family "FM" (name from event-id order) */
    V850FAKE_KEY_GUI8 = 0x11,              /* GUI 8: AL ChangeMainAudioSourceTo */
    V850FAKE_KEY_GUI7 = 0x12,              /* GUI 7: AL ChangeMainAudioSource(1) */
    V850FAKE_KEY_BAND_XM_GUESS = 0x13,     /* GUI 10, event family "XM" (name from event-id order) */
    V850FAKE_KEY_GUI6 = 0x14,              /* GUI 6: AL ChangeMainAudioSource(0), Home -> FM screen */
    V850FAKE_KEY_BACK = 0x15,              /* GUI 11 -> one level back (a hold gives GUI's long event) */
    /* 0x17 (GUI 19), 0x1e (GUI 17), 0x1f (GUI 18): the keys of the navigation faceplate (RPT, NAV,
     * DEST by event-id order).  Deliberately not named and not offered on the control panel;
     * a raw `key 0x1e tap` still sends them. */
    V850FAKE_KEY_GUI15 = 0x18,             /* GUI 15 */
    V850FAKE_KEY_GUI16 = 0x19,             /* GUI 16 */
    V850FAKE_KEY_GUI14 = 0x1a,             /* GUI 14: AL ChangeMainAudioSource(10) */
    V850FAKE_KEY_PHONE = 0x1d,             /* GUI 21 -> AL Phone; hold: toggles mute */
    V850FAKE_KEY_EJECT = 0x24,             /* GUI 26, CDEject; withheld by the real V850 until the HMI is up; no AL request without media */
    V850FAKE_KEY_MUTE = 0x27,              /* GUI 62 -> AL ToggleAudioMute */
    V850FAKE_KEY_AS = 0x3d,                /* GUI 25 -> band label "AS 1 of 2"; hold 1.5 s: autostore */
    V850FAKE_KEY_TP = 0x45,                /* GUI 50 -> Configuration > Time and Date.  On the Volt "TP" = Time Program
                                            * ("Press to set the time", infotainment manual p.7) */
    V850FAKE_KEY_TP_RDS_GUESS = 0x60,      /* GUI 24 -> AL FmToggleTP: the RDS traffic-programme key of other vehicles */
    V850FAKE_KEY_POWER = 0x4d,             /* GUI 2, TogglePower (VOL/PWR push); wake key */
    V850FAKE_KEY_TUNE_PUSH = 0x4e,         /* GUI 1, "select" (TUNE/MENU push) */
    V850FAKE_KEY_PLAY_PAUSE = 0x4f,        /* GUI 28 */
    V850FAKE_KEY_TONE = 0x5c,              /* GUI 22 -> Tone Settings */
    V850FAKE_KEY_FAV = 0x5d,               /* GUI 27 -> AL TogglePresetPage */
    V850FAKE_KEY_LEAF = 0x67,              /* GUI 54: the Leaf button (Power Flow / Charging / Energy Information) ->
                                            * leaves the HMI layer for the energy app (AL MiscForeignAppOnReq) */
    V850FAKE_KEY_HOME = 0x68,              /* GUI 61 -> Home Page; a hold does nothing (GUI t1 1500 ms, no long event) */
    V850FAKE_KEY_SOURCE = 0x69,            /* GUI 60 -> AL SWCChangeAudioSrc (cycles the source) */
    /* joystick family (GUI 35..42; names from the event-id order, GUESS): not on the Volt */
    V850FAKE_KEY_JOY_UP_RIGHT_GUESS = 0x51,   /* GUI 35 */
    V850FAKE_KEY_JOY_DOWN_RIGHT_GUESS = 0x52, /* GUI 39 */
    V850FAKE_KEY_JOY_LEFT_GUESS = 0x53,       /* GUI 37 */
    V850FAKE_KEY_JOY_RIGHT_GUESS = 0x54,      /* GUI 41 */
    V850FAKE_KEY_JOY_UP_LEFT_GUESS = 0x61,    /* GUI 42 */
    V850FAKE_KEY_JOY_DOWN_GUESS = 0x62,       /* GUI 38 */
    V850FAKE_KEY_JOY_DOWN_LEFT_GUESS = 0x63,  /* GUI 40 */
    V850FAKE_KEY_JOY_UP_GUESS = 0x64,         /* GUI 36 */
    /* DIAG is NOT a button: the V850 makes it from POWER (0x4d) + TONE (0x5c) pressed together
     * (combo table 0x10fccc, FUN_000a6a2a; the second row {0x4d, 0x15} -> 200 is POWER + BACK,
     * internal event 0x926 only, never sent to the HMI).  GUI 51 -> AL EngineeringEnterDiagnosticsMenu,
     * "Diagnostics Mode Main Menu".  The fake does not implement the combos: it injects the result. */
    V850FAKE_KEY_DIAG = 0x5b,
    /* climate keys have NO GUI key id (HVAC state reaches HMI_AL as status events, not 0x8a
     * frames); the panel buttons send the inert code 0x0c, which HMI_AL drops. */
    V850FAKE_KEY_TEMP_L_UP = V850FAKE_KEY_NOP, V850FAKE_KEY_TEMP_L_DOWN = V850FAKE_KEY_NOP,
    V850FAKE_KEY_TEMP_R_UP = V850FAKE_KEY_NOP, V850FAKE_KEY_TEMP_R_DOWN = V850FAKE_KEY_NOP,
    V850FAKE_KEY_FAN_UP = V850FAKE_KEY_NOP, V850FAKE_KEY_FAN_DOWN = V850FAKE_KEY_NOP,
    V850FAKE_KEY_AUTO = V850FAKE_KEY_NOP, V850FAKE_KEY_CLIMATE = V850FAKE_KEY_NOP,
    V850FAKE_KEY_DEFROST_FRONT = V850FAKE_KEY_NOP, V850FAKE_KEY_DEFROST_REAR = V850FAKE_KEY_NOP,
    V850FAKE_KEY_SEAT_L = V850FAKE_KEY_NOP, V850FAKE_KEY_SEAT_R = V850FAKE_KEY_NOP,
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
