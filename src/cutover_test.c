#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "cutover_proto.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *name, const char *detail) {
    if (cond) {
        g_pass++;
        printf("  [PASS] %-44s | %s\n", name, detail);
    } else {
        g_fail++;
        printf("  [FAIL] %-44s | %s\n", name, detail);
    }
    fflush(stdout);
}

static int uds_call(cutover_uds_msg_t *m) {
    int fd = open(CUTOVER_UDS_PATH, O_RDWR);
    if (fd < 0) return errno;
    int rc = devctl(fd, DCMD_CUTOVER_UDS_CMD, m, sizeof(*m), NULL);
    close(fd);
    return rc;
}

static int send_can_brake(uint8_t pedal, uint8_t speed, uint8_t seq, cutover_brake_io_t *out) {
    int fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    if (fd < 0) return errno;
    memset(out, 0, sizeof(*out));
    out->req.can_id  = CAN_ID_BRAKE_CMD;
    out->req.can_dlc = 4;
    out->req.data[0] = pedal;
    out->req.data[1] = speed;
    out->req.data[2] = seq;
    out->req.data[3] = cutover_can_crc8(out->req.data, 3);
    int rc = devctl(fd, DCMD_CUTOVER_BRAKE_IO, out, sizeof(*out), NULL);
    close(fd);
    return rc;
}

static int stage_and_swap(uint32_t ver, uint32_t mode, uint32_t crc, cutover_uds_msg_t *res) {
    cutover_uds_msg_t dl;
    memset(&dl, 0, sizeof(dl));
    dl.sid = UDS_SID_REQUEST_DOWNLOAD;
    dl.target_version = ver;
    dl.ecu_mode = mode;
    dl.image_crc32 = crc;
    int rc = uds_call(&dl);
    if (rc != EOK || dl.resp_sid == UDS_SID_NEGATIVE_RESP) {
        *res = dl;
        return rc;
    }

    memset(res, 0, sizeof(*res));
    res->sid = UDS_SID_ROUTINE_CONTROL;
    res->routine_id = UDS_ROUTINE_SHADOW_SWAP;
    res->shadow_frames = 100;
    return uds_call(res);
}

int main(void) {
    printf("\n================================================================================\n");
    printf("  CUTOVER - Zero-Downtime ISO 14229 UDS / ISO 11898 CAN ECU Hot-Swap on QNX 8.0\n");
    printf("================================================================================\n");
    fflush(stdout);

    /* TEST 1: Baseline ISO 11898 CAN frame processing on ECU v1 */
    int ok_frames = 0;
    uint32_t ver_seen = 0;
    for (int i = 0; i < 100; i++) {
        cutover_brake_io_t bio;
        if (send_can_brake((uint8_t)(i % 101), 60, (uint8_t)i, &bio) == EOK) {
            uint16_t got = (uint16_t)(bio.resp.data[0] | (bio.resp.data[1] << 8));
            uint16_t exp = cutover_compute_torque((uint8_t)(i % 101), 60);
            if (got == exp && bio.ecu_version == 1) {
                ok_frames++;
                ver_seen = bio.ecu_version;
            }
        }
    }
    char buf[128];
    snprintf(buf, sizeof(buf), "%d/100 CAN 0x101 frames OK on ECU v%u (0 drops)", ok_frames, ver_seen);
    check(ok_frames == 100, "T1 Baseline Live ECU v1 (ISO 11898 CAN)", buf);

    /* TEST 2: Attack 1 — Tampered firmware CRC32 digest */
    cutover_uds_msg_t r;
    stage_and_swap(2, ECU_MODE_V2_GOOD, 0xBAD0C0DEu, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.nrc == UDS_NRC_GENERAL_PROG_FAILURE && r.active_version == 1,
          "T2 Attack: Tampered CRC32 Digest", r.detail);

    /* TEST 3: Attack 2 - Unauthorized unprivileged caller (ConnectClientInfoExt) */
    cutover_uds_msg_t ur_res;
    memset(&ur_res, 0, sizeof(ur_res));
    ur_res.sid = UDS_SID_REQUEST_DOWNLOAD;
    ur_res.target_version = 2;
    ur_res.ecu_mode = ECU_MODE_V2_GOOD;
    ur_res.image_crc32 = cutover_expected_crc(2, ECU_MODE_V2_GOOD);
    if (seteuid(1000) == 0) {
        uds_call(&ur_res);
        seteuid(0);
    }
    check(ur_res.resp_sid == UDS_SID_NEGATIVE_RESP && ur_res.nrc == UDS_NRC_SECURITY_ACCESS_DENIED,
          "T3 Attack: Unprivileged UDS Caller (euid=1000)", ur_res.detail);

    /* TEST 4: Attack 3 — Silent +40% torque overshoot bug caught in live shadow diff */
    stage_and_swap(2, ECU_MODE_V2_BAD_MATH, cutover_expected_crc(2, ECU_MODE_V2_BAD_MATH), &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 1,
          "T4 Attack: Corrupted Torque Math (+40%)", r.detail);

    /* TEST 5: Attack 4 — Live SIGSEGV crash mid-swap isolated by QNX microkernel */
    stage_and_swap(2, ECU_MODE_V2_CRASH, cutover_expected_crc(2, ECU_MODE_V2_CRASH), &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 1,
          "T5 Attack: Candidate SIGSEGV Mid-Swap", r.detail);

    /* TEST 6: Attack 5 — Hung firmware caught by QNX TimerTimeout */
    stage_and_swap(2, ECU_MODE_V2_HANG, cutover_expected_crc(2, ECU_MODE_V2_HANG), &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.nrc == UDS_NRC_TIMEOUT && r.frames_dropped == 0 && r.active_version == 1,
          "T6 Attack: Hung ECU Watchdog (TimerTimeout)", r.detail);

    /* TEST 7 (50% THROTTLE): Valid signed ECU v2 passes 100/100 shadow diff -> atomic _RESMGR_FLAG_BEFORE cutover! */
    stage_and_swap(2, ECU_MODE_V2_GOOD, cutover_expected_crc(2, ECU_MODE_V2_GOOD), &r);
    cutover_brake_io_t post_bio;
    int post_rc = send_can_brake(80, 100, 0x77, &post_bio);
    check(r.resp_sid == (UDS_SID_ROUTINE_CONTROL + UDS_SID_POSITIVE_OFFSET) &&
          r.frames_verified == 100 && r.frames_dropped == 0 &&
          post_rc == EOK && post_bio.ecu_version == 2,
          "T7 THROTTLE: Live v1->v2 Cutover", r.detail);

    /* TEST 8: Attack 6 - Malformed ISO 11898 CAN CRC8 frame rejected by active ECU v2 */
    int bad_fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    cutover_brake_io_t bad_io;
    memset(&bad_io, 0, sizeof(bad_io));
    bad_io.req.can_id  = CAN_ID_BRAKE_CMD;
    bad_io.req.can_dlc = 4;
    bad_io.req.data[0] = 50; bad_io.req.data[1] = 80; bad_io.req.data[2] = 1;
    bad_io.req.data[3] = 0xFF; /* corrupted CRC8 */
    int bad_rc = (bad_fd >= 0) ? devctl(bad_fd, DCMD_CUTOVER_BRAKE_IO, &bad_io, sizeof(bad_io), NULL) : -1;
    if (bad_fd >= 0) close(bad_fd);
    snprintf(buf, sizeof(buf), "Malformed CAN CRC8 rejected with errno=%d (EBADMSG=%d)", bad_rc, EBADMSG);
    check(bad_rc == EBADMSG, "T8 Attack: Corrupted ISO 11898 CAN CRC8", buf);

    /* TEST 9: Attack 7 - Post-cutover v3 math bug caught while v2 stays live */
    stage_and_swap(3, ECU_MODE_V2_BAD_MATH, cutover_expected_crc(3, ECU_MODE_V2_BAD_MATH), &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 2,
          "T9 Attack: Post-Cutover v3 Torque Bug", r.detail);

    /* TEST 10 (50% THROTTLE #2): Back-to-back live v2->v3 zero-downtime hot-swap */
    stage_and_swap(3, ECU_MODE_V2_GOOD, cutover_expected_crc(3, ECU_MODE_V2_GOOD), &r);
    post_rc = send_can_brake(95, 120, 0x88, &post_bio);
    check(r.resp_sid == (UDS_SID_ROUTINE_CONTROL + UDS_SID_POSITIVE_OFFSET) &&
          r.frames_verified == 100 && r.frames_dropped == 0 &&
          post_rc == EOK && post_bio.ecu_version == 3,
          "T10 THROTTLE: Live v2->v3 Back-to-Back", r.detail);

    printf("--------------------------------------------------------------------------------\n");
    printf("  SUMMARY: %d/%d TESTS PASSED | Active ECU on %s = v%u (pid=%u)\n",
           g_pass, g_pass + g_fail, CUTOVER_BRAKE_PATH, post_bio.ecu_version, post_bio.ecu_pid);
    printf("================================================================================\n\n");
    fflush(stdout);

    return (g_fail == 0) ? 0 : 1;
}
