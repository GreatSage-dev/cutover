#ifndef CUTOVER_PROTO_H
#define CUTOVER_PROTO_H

#include <stdint.h>
#include <stdio.h>
#include <devctl.h>

/* QNX Resource Manager mount points */
#define CUTOVER_BRAKE_PATH   "/dev/ecu/brake"
#define CUTOVER_SHADOW_PATH  "/dev/ecu/brake_shadow"
#define CUTOVER_UDS_PATH     "/dev/cutover/uds"
#define CUTOVER_ECU_BINARY   "/proc/boot/brake_ecu"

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
    ECU_MODE_V1_BASELINE = 1,
    ECU_MODE_V2_GOOD     = 2,
    ECU_MODE_V2_BAD_MATH = 3,
    ECU_MODE_V2_CRASH    = 4,
    ECU_MODE_V2_HANG     = 5
} cutover_ecu_mode_t;

/* UDS command payload over /dev/cutover/uds */
typedef struct {
    uint8_t  sid;
    uint8_t  subfunc;
    uint16_t routine_id;
    uint32_t target_version;
    uint32_t ecu_mode;
    uint32_t image_crc32;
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
    char     detail[112];
} cutover_uds_msg_t;

/* QNX devctl() command codes */
#define DCMD_CUTOVER_BRAKE_IO   __DIOTF(_DCMD_MISC, 1, cutover_brake_io_t)
#define DCMD_CUTOVER_PROMOTE    __DION(_DCMD_MISC, 2)
#define DCMD_CUTOVER_SHUTDOWN   __DION(_DCMD_MISC, 3)
#define DCMD_CUTOVER_UDS_CMD    __DIOTF(_DCMD_MISC, 4, cutover_uds_msg_t)

/* Deterministic IEEE 802.3 CRC32 */
static inline uint32_t cutover_crc32(const uint8_t *buf, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

/* Real IEEE 802.3 CRC32 computed over the actual ELF binary file on QNX */
static inline int cutover_file_crc32(const char *path, uint32_t *out_crc, uint32_t *out_bytes) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    uint32_t crc = 0xFFFFFFFFu;
    uint32_t total = 0;
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        total += (uint32_t)n;
        for (size_t i = 0; i < n; i++) {
            crc ^= buf[i];
            for (int b = 0; b < 8; b++) {
                crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
            }
        }
    }
    fclose(fp);
    if (out_crc) *out_crc = ~crc;
    if (out_bytes) *out_bytes = total;
    return 0;
}

/* Deterministic ASIL-D braking torque law (Nm, clamped 0..4000) */
static inline uint16_t cutover_compute_torque(uint8_t pedal_pct, uint8_t speed_kph) {
    uint32_t t = ((uint32_t)pedal_pct * 32u) + ((uint32_t)speed_kph * 4u);
    return (t > 4000u) ? 4000u : (uint16_t)t;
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
