#ifndef CUTOVER_PROTO_H
#define CUTOVER_PROTO_H

#include <stdint.h>
#include <stdio.h>
#include <devctl.h>
#include "cutover_crypto.h"

/* QNX Resource Manager mount points */
#define CUTOVER_BRAKE_PATH   "/dev/ecu/brake"
#define CUTOVER_SHADOW_PATH  "/dev/ecu/brake_shadow"
#define CUTOVER_UDS_PATH     "/dev/cutover/uds"
#define CUTOVER_ECU_BINARY   "/proc/boot/brake_ecu"

/* Demo OEM HMAC-SHA256 key (production systems store keys in HSM/SHE) */
#define CUTOVER_OEM_KEY      "QNX8-CUTOVER-OEM-DEMO-KEY-2026"
#define CUTOVER_OEM_KEY_LEN  30u
#define CUTOVER_MAX_TORQUE   4000u

/* ISO 11898 CAN IDs */
#define CAN_ID_BRAKE_CMD     0x101u
#define CAN_ID_BRAKE_ACT     0x201u

/* Standard 16-byte ISO 11898 CAN frame */
typedef struct {
    uint32_t can_id;
    uint8_t  can_dlc;
    uint8_t  pad[3];
    uint8_t  data[8];
} cutover_can_frame_t;

/* Brake request/response pair passed over QNX devctl() */
typedef struct {
    cutover_can_frame_t req;
    cutover_can_frame_t resp;
    uint32_t            ecu_version;
    uint32_t            ecu_pid;
    uint64_t            proc_cycles;
} cutover_brake_io_t;

/* ISO 14229 UDS Service IDs & Negative Response Codes */
#define UDS_SID_REQUEST_DOWNLOAD  0x34u
#define UDS_SID_TRANSFER_DATA     0x36u
#define UDS_SID_ROUTINE_CONTROL   0x31u
#define UDS_SID_POSITIVE_OFFSET   0x40u
#define UDS_SID_NEGATIVE_RESP     0x7Fu

#define UDS_ROUTINE_SHADOW_SWAP   0x0201u
#define UDS_ROUTINE_ROLLBACK      0x0202u

#define UDS_NRC_CONDITIONS_NOT_CORRECT 0x22u
#define UDS_NRC_SECURITY_ACCESS_DENIED 0x33u
#define UDS_NRC_GENERAL_PROG_FAILURE   0x72u
#define UDS_NRC_TIMEOUT                0x78u

/* Candidate ECU firmware modes for deterministic adversarial testing */
typedef enum {
    ECU_MODE_V1_BASELINE    = 1,
    ECU_MODE_V2_CALIB_PLUS5 = 2, /* Real +5% wet-road calibration fix (inside +/-10% safety envelope) */
    ECU_MODE_V2_BAD_MATH    = 3, /* +40% runaway torque bug (violates +/-10% safety envelope) */
    ECU_MODE_V2_CRASH       = 4, /* Deliberate SIGSEGV mid-swap */
    ECU_MODE_V2_HANG        = 5  /* Deliberate infinite-loop DoS */
} cutover_ecu_mode_t;

/* UDS command payload over /dev/cutover/uds */
typedef struct {
    uint8_t  sid;
    uint8_t  subfunc;
    uint16_t routine_id;
    uint32_t target_version;
    uint32_t ecu_mode;
    uint8_t  max_delta_pct;   /* Declared safety envelope tolerance vs active ECU (e.g. 10%) */
    uint8_t  pad_req[3];
    uint8_t  image_hmac[32];  /* RFC 2104 HMAC-SHA256 over ELF binary + manifest */
    uint32_t shadow_frames;
    /* Response fields filled by supervisor */
    uint8_t  resp_sid;
    uint8_t  nrc;
    uint16_t reserved;
    uint32_t frames_verified;
    uint32_t frames_dropped;
    uint32_t active_version;
    uint64_t mount_us;
    uint64_t cutover_us;
    char     detail[120];
} cutover_uds_msg_t;

/* QNX devctl() command codes */
#define DCMD_CUTOVER_BRAKE_IO   __DIOTF(_DCMD_MISC, 1, cutover_brake_io_t)
#define DCMD_CUTOVER_PROMOTE    __DION(_DCMD_MISC, 2)
#define DCMD_CUTOVER_SHUTDOWN   __DION(_DCMD_MISC, 3)
#define DCMD_CUTOVER_UDS_CMD    __DIOTF(_DCMD_MISC, 4, cutover_uds_msg_t)

/* Deterministic ASIL-D braking torque law (Nm, clamped 0..4000; 0 pedal => 0 torque) */
static inline uint16_t cutover_compute_torque(uint8_t pedal_pct, uint8_t speed_kph) {
    if (pedal_pct == 0) return 0;
    uint32_t t = ((uint32_t)pedal_pct * 32u) + ((uint32_t)speed_kph * 4u);
    return (t > CUTOVER_MAX_TORQUE) ? (uint16_t)CUTOVER_MAX_TORQUE : (uint16_t)t;
}

/* Safety Envelope Validator: allows legitimate calibrated behavior changes within signed delta
 * while blocking runaway overshoot, phantom zero-pedal braking, or out-of-range torque. */
static inline int cutover_envelope_ok(uint8_t pedal_pct, uint16_t live_tq,
                                      uint16_t cand_tq, uint8_t max_delta_pct) {
    if (cand_tq > CUTOVER_MAX_TORQUE) return 0;
    if (pedal_pct == 0 && cand_tq != 0) return 0; /* Hard invariant: zero unintended braking */
    if (live_tq == 0) return (cand_tq == 0);
    uint32_t diff = (cand_tq >= live_tq) ? (uint32_t)(cand_tq - live_tq) : (uint32_t)(live_tq - cand_tq);
    return (diff * 100u) <= ((uint32_t)live_tq * (uint32_t)max_delta_pct);
}

static inline uint8_t cutover_can_crc8(const uint8_t *d, uint32_t n) {
    uint8_t c = 0x5Au;
    for (uint32_t i = 0; i < n; i++) {
        c ^= d[i];
        c = (uint8_t)((c << 1) | (c >> 7));
    }
    return c;
}

#endif /* CUTOVER_PROTO_H */
