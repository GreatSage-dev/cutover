#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sys/wait.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "../src/cutover_proto.h"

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

static int stage_and_swap(uint32_t ver, uint32_t mode, uint8_t max_delta_pct,
                          const uint8_t mac[32], cutover_uds_msg_t *res) {
    cutover_uds_msg_t dl;
    memset(&dl, 0, sizeof(dl));
    dl.sid = UDS_SID_REQUEST_DOWNLOAD;
    dl.target_version = ver;
    dl.ecu_mode = mode;
    dl.max_delta_pct = max_delta_pct;
    memcpy(dl.image_hmac, mac, 32);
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

/* Real concurrent vehicle CAN client streaming continuously during faults & live cutovers */
typedef struct {
    volatile int running;
    uint32_t sent;
    uint32_t actuated;
    uint32_t lost;
    uint32_t reconnects;
    uint32_t seen_mask;
} live_stream_stats_t;

static void *live_vehicle_can_thread(void *arg) {
    live_stream_stats_t *st = (live_stream_stats_t *)arg;
    int fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    uint8_t seq = 0;

    while (st->running) {
        cutover_brake_io_t bio;
        memset(&bio, 0, sizeof(bio));
        bio.req.can_id  = CAN_ID_BRAKE_CMD;
        bio.req.can_dlc = 4;
        bio.req.data[0] = (uint8_t)(25 + (seq % 60));
        bio.req.data[1] = 90;
        bio.req.data[2] = seq;
        bio.req.data[3] = cutover_can_crc8(bio.req.data, 3);
        st->sent++;

        int rc = (fd >= 0) ? devctl(fd, DCMD_CUTOVER_BRAKE_IO, &bio, sizeof(bio), NULL) : EBADF;
        if (rc != EOK) {
            if (fd >= 0) close(fd);
            fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
            st->reconnects++;
            if (fd >= 0) {
                rc = devctl(fd, DCMD_CUTOVER_BRAKE_IO, &bio, sizeof(bio), NULL);
            }
        }

        if (rc == EOK) {
            uint16_t got = (uint16_t)(bio.resp.data[0] | (bio.resp.data[1] << 8));
            uint16_t base = cutover_compute_torque(bio.req.data[0], bio.req.data[1]);
            if (cutover_envelope_ok(bio.req.data[0], base, got, 10)) {
                st->actuated++;
                if (bio.ecu_version >= 1 && bio.ecu_version <= 3) {
                    st->seen_mask |= (1u << bio.ecu_version);
                }
            } else {
                st->lost++;
            }
        } else {
            st->lost++;
        }

        seq++;
        usleep(4000);
    }

    if (fd >= 0) close(fd);
    return NULL;
}

int main(void) {
    printf("\n================================================================================\n");
    printf("  CUTOVER - Zero-Downtime ISO 14229 UDS / ISO 11898 CAN ECU Hot-Swap on QNX 8.0\n");
    printf("================================================================================\n");
    fflush(stdout);

    uint8_t mac_v2[32], mac_v3[32], forged_mac[32];
    uint32_t elf_bytes = 0;
    if (cutover_hmac_elf(CUTOVER_ECU_BINARY, (const uint8_t *)CUTOVER_OEM_KEY,
                         CUTOVER_OEM_KEY_LEN, 2, 10, mac_v2, &elf_bytes) != 0 ||
        cutover_hmac_elf(CUTOVER_ECU_BINARY, (const uint8_t *)CUTOVER_OEM_KEY,
                         CUTOVER_OEM_KEY_LEN, 3, 10, mac_v3, NULL) != 0) {
        printf("  [FAIL] Could not compute HMAC-SHA256 for %s\n", CUTOVER_ECU_BINARY);
        return 1;
    }
    memcpy(forged_mac, mac_v2, 32);
    forged_mac[0] ^= 0xFFu;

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
    char buf[160];
    snprintf(buf, sizeof(buf), "%d/100 CAN 0x101 frames OK on ECU v%u (ELF=%uB, HMAC=%02X%02X..)",
             ok_frames, ver_seen, elf_bytes, mac_v2[0], mac_v2[1]);
    check(ok_frames == 100, "T1 Baseline Live ECU v1 (ISO 11898 CAN)", buf);

    /* TEST 2: Attack 1 - Forged HMAC-SHA256 signature rejected before posix_spawn */
    cutover_uds_msg_t r;
    stage_and_swap(2, ECU_MODE_V2_CALIB_PLUS5, 10, forged_mac, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.nrc == UDS_NRC_SECURITY_ACCESS_DENIED && r.active_version == 1,
          "T2 Attack: Forged HMAC-SHA256 Signature", r.detail);

    /* TEST 3: Attack 2 - Unauthorized unprivileged caller (ConnectClientInfoExt) */
    cutover_uds_msg_t ur_res;
    memset(&ur_res, 0, sizeof(ur_res));
    ur_res.sid = UDS_SID_REQUEST_DOWNLOAD;
    ur_res.target_version = 2;
    ur_res.ecu_mode = ECU_MODE_V2_CALIB_PLUS5;
    ur_res.max_delta_pct = 10;
    memcpy(ur_res.image_hmac, mac_v2, 32);
    if (seteuid(1000) == 0) {
        uds_call(&ur_res);
        seteuid(0);
    }
    check(ur_res.resp_sid == UDS_SID_NEGATIVE_RESP && ur_res.nrc == UDS_NRC_SECURITY_ACCESS_DENIED,
          "T3 Attack: Unprivileged UDS Caller (euid=1000)", ur_res.detail);

    /* Start real concurrent vehicle CAN client streaming continuously across T4..T10 */
    live_stream_stats_t stream;
    memset(&stream, 0, sizeof(stream));
    stream.running = 1;
    pthread_t stream_th;
    pthread_create(&stream_th, NULL, live_vehicle_can_thread, &stream);
    usleep(30000);

    /* TEST 4: Attack 3 - +40% runaway overshoot violates +/-10% safety envelope */
    stage_and_swap(2, ECU_MODE_V2_BAD_MATH, 10, mac_v2, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 1,
          "T4 Attack: +40% Overshoot (Outside +/-10%)", r.detail);

    /* TEST 5: Attack 4 - Live SIGSEGV crash mid-swap isolated by QNX microkernel */
    stage_and_swap(2, ECU_MODE_V2_CRASH, 10, mac_v2, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 1,
          "T5 Attack: Candidate SIGSEGV Mid-Swap", r.detail);

    /* TEST 6: Attack 5 - Hung firmware caught by supervisor watchdog */
    stage_and_swap(2, ECU_MODE_V2_HANG, 10, mac_v2, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.nrc == UDS_NRC_TIMEOUT && r.frames_dropped == 0 && r.active_version == 1,
          "T6 Attack: Hung ECU Watchdog (SIGKILL)", r.detail);

    /* TEST 7 (50% THROTTLE): Real +5% wet-road calibration fix (inside +/-10% envelope) -> hot-swap! */
    stage_and_swap(2, ECU_MODE_V2_CALIB_PLUS5, 10, mac_v2, &r);
    cutover_brake_io_t post_bio;
    int post_rc = send_can_brake(50, 50, 0x77, &post_bio);
    uint16_t v1_base = cutover_compute_torque(50, 50); /* 1800 Nm */
    uint16_t v2_got  = (uint16_t)(post_bio.resp.data[0] | (post_bio.resp.data[1] << 8)); /* 1890 Nm (+5%) */
    check(r.resp_sid == (UDS_SID_ROUTINE_CONTROL + UDS_SID_POSITIVE_OFFSET) &&
          r.frames_verified == 100 && r.frames_dropped == 0 &&
          post_rc == EOK && post_bio.ecu_version == 2 && v2_got == ((v1_base * 105u) / 100u),
          "T7 THROTTLE: Live v1->v2 (+5% Calib Fix)", r.detail);
    usleep(30000);

    /* TEST 8: Attack 6 - Malformed ISO 11898 CAN CRC8 frame rejected by active ECU v2 */
    int bad_fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    cutover_brake_io_t bad_io;
    memset(&bad_io, 0, sizeof(bad_io));
    bad_io.req.can_id  = CAN_ID_BRAKE_CMD;
    bad_io.req.can_dlc = 4;
    bad_io.req.data[0] = 50; bad_io.req.data[1] = 80; bad_io.req.data[2] = 1;
    bad_io.req.data[3] = 0xFF;
    int bad_rc = (bad_fd >= 0) ? devctl(bad_fd, DCMD_CUTOVER_BRAKE_IO, &bad_io, sizeof(bad_io), NULL) : -1;
    if (bad_fd >= 0) close(bad_fd);
    snprintf(buf, sizeof(buf), "Malformed CAN CRC8 rejected with errno=%d (EBADMSG=%d)", bad_rc, EBADMSG);
    check(bad_rc == EBADMSG, "T8 Attack: Corrupted ISO 11898 CAN CRC8", buf);

    /* TEST 9: Attack 7 - Post-cutover v3 runaway overshoot caught while v2 stays live */
    stage_and_swap(3, ECU_MODE_V2_BAD_MATH, 10, mac_v3, &r);
    check(r.resp_sid == UDS_SID_NEGATIVE_RESP && r.frames_dropped == 0 && r.active_version == 2,
          "T9 Attack: Post-Cutover v3 Overshoot", r.detail);

    /* TEST 10 (50% THROTTLE #2): Back-to-back live v2->v3 hot-swap */
    stage_and_swap(3, ECU_MODE_V2_CALIB_PLUS5, 10, mac_v3, &r);
    post_rc = send_can_brake(95, 120, 0x88, &post_bio);
    check(r.resp_sid == (UDS_SID_ROUTINE_CONTROL + UDS_SID_POSITIVE_OFFSET) &&
          r.frames_verified == 100 && r.frames_dropped == 0 &&
          post_rc == EOK && post_bio.ecu_version == 3,
          "T10 THROTTLE: Live v2->v3 Back-to-Back", r.detail);
    usleep(30000);

    /* Stop concurrent live vehicle CAN client and verify 0 lost brake actuations across v1->v2->v3 */
    stream.running = 0;
    pthread_join(stream_th, NULL);
    snprintf(buf, sizeof(buf), "%u/%u live frames actuated, %u lost, %u zero-loss reconnects (v1+v2+v3)",
             stream.actuated, stream.sent, stream.lost, stream.reconnects);
    check(stream.sent >= 30 && stream.lost == 0 && stream.seen_mask == ((1u << 1) | (1u << 2) | (1u << 3)),
          "T11 CONCURRENT: Live Vehicle CAN Stream", buf);

    printf("--------------------------------------------------------------------------------\n");
    printf("  SUMMARY: %d/%d TESTS PASSED | Active ECU on %s = v%u (v1=1800Nm -> v2=%uNm +5%%)\n",
           g_pass, g_pass + g_fail, CUTOVER_BRAKE_PATH, post_bio.ecu_version, v2_got);
    printf("================================================================================\n\n");
    fflush(stdout);

    return (g_fail == 0) ? 0 : 1;
}
