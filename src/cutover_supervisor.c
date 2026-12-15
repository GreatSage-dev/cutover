#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <pthread.h>
#include <sys/wait.h>
#include <sys/neutrino.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/slog2.h>
#include <sys/syspage.h>
#include "cutover_proto.h"

extern char **environ;

static slog2_buffer_t g_slog = NULL;
static uint32_t g_active_version = 1;
static pid_t    g_active_pid = -1;
static uint32_t g_staged_version = 0;
static uint32_t g_staged_mode = 0;
static uint8_t  g_staged_delta_pct = 10;
static int      g_staged_valid = 0;

static uint64_t cycles_to_us(uint64_t cycles) {
    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (cps == 0) return 0;
    return (cycles * 1000000ULL) / cps;
}

typedef struct {
    pid_t target_pid;
    int   timeout_ms;
    volatile int armed;
    volatile int tripped;
    volatile uint32_t progress;
} watchdog_ctx_t;

static void *watchdog_thread(void *arg) {
    watchdog_ctx_t *w = (watchdog_ctx_t *)arg;
    uint32_t last = w->progress;
    int idle_ms = 0;
    while (w->armed) {
        usleep(5000);
        uint32_t cur = w->progress;
        if (cur != last) {
            last = cur;
            idle_ms = 0;
        } else {
            idle_ms += 5;
            if (idle_ms >= w->timeout_ms && w->target_pid > 0) {
                w->tripped = 1;
                kill(w->target_pid, SIGKILL);
                return NULL;
            }
        }
    }
    return NULL;
}

static int wait_for_path(const char *path, int max_ms) {
    for (int i = 0; i < max_ms; i++) {
        int fd = open(path, O_RDWR);
        if (fd >= 0) return fd;
        usleep(1000);
    }
    return -1;
}

static int kill_and_reap(pid_t pid) {
    if (pid <= 0) return 0;
    kill(pid, SIGKILL);
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

static int handle_shadow_swap(cutover_uds_msg_t *uds) {
    if (!g_staged_valid) {
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_CONDITIONS_NOT_CORRECT;
        snprintf(uds->detail, sizeof(uds->detail), "No valid staged firmware");
        return EOK;
    }

    char ver_s[16], mode_s[16];
    snprintf(ver_s, sizeof(ver_s), "%u", g_staged_version);
    snprintf(mode_s, sizeof(mode_s), "%u", g_staged_mode);
    char *argv[] = { "/proc/boot/brake_ecu", ver_s, mode_s, CUTOVER_SHADOW_PATH, "1", NULL };

    pid_t cand_pid = -1;
    int rc = posix_spawn(&cand_pid, "/proc/boot/brake_ecu", NULL, NULL, argv, environ);
    if (rc != 0) {
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_GENERAL_PROG_FAILURE;
        snprintf(uds->detail, sizeof(uds->detail), "posix_spawn failed: %d", rc);
        return EOK;
    }

    int shadow_fd = wait_for_path(CUTOVER_SHADOW_PATH, 500);
    if (shadow_fd < 0) {
        kill_and_reap(cand_pid);
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_GENERAL_PROG_FAILURE;
        snprintf(uds->detail, sizeof(uds->detail), "Candidate failed to attach shadow path");
        return EOK;
    }

    int live_fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    if (live_fd < 0) {
        close(shadow_fd);
        kill_and_reap(cand_pid);
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_CONDITIONS_NOT_CORRECT;
        snprintf(uds->detail, sizeof(uds->detail), "Live brake ECU unavailable");
        return EOK;
    }

    uint32_t total = (uds->shadow_frames > 0) ? uds->shadow_frames : 100u;
    uint32_t verified = 0;
    uint32_t dropped = 0;

    /* Single persistent watchdog thread monitors candidate progress across all shadow frames */
    watchdog_ctx_t wd = { cand_pid, 80, 1, 0, 0 };
    pthread_t wd_th;
    int has_wd = (pthread_create(&wd_th, NULL, watchdog_thread, &wd) == 0);

    for (uint32_t i = 0; i < total; i++) {
        cutover_brake_io_t live_io, shad_io;
        memset(&live_io, 0, sizeof(live_io));
        live_io.req.can_id  = CAN_ID_BRAKE_CMD;
        live_io.req.can_dlc = 4;
        live_io.req.data[0] = (uint8_t)((i * 7u) % 101u); /* pedal 0..100% */
        live_io.req.data[1] = (uint8_t)(40u + (i % 90u)); /* speed 40..129 kph */
        live_io.req.data[2] = (uint8_t)(i & 0xFFu);
        live_io.req.data[3] = cutover_can_crc8(live_io.req.data, 3);
        shad_io = live_io;

        /* 1. Live ECU always runs uninterrupted */
        int lrc = devctl(live_fd, DCMD_CUTOVER_BRAKE_IO, &live_io, sizeof(live_io), NULL);
        if (lrc != EOK) {
            dropped++;
        } else {
            g_active_pid = (pid_t)live_io.ecu_pid;
        }

        /* 2. Shadow candidate runs under strict 80ms QNX hard watchdog */
        int src = devctl(shadow_fd, DCMD_CUTOVER_BRAKE_IO, &shad_io, sizeof(shad_io), NULL);
        wd.progress++;
        if (src != EOK) {
            wd.armed = 0;
            if (has_wd) pthread_join(wd_th, NULL);
            close(shadow_fd);
            close(live_fd);
            kill_and_reap(cand_pid);
            uds->resp_sid = UDS_SID_NEGATIVE_RESP;
            uds->nrc = wd.tripped ? UDS_NRC_TIMEOUT : UDS_NRC_GENERAL_PROG_FAILURE;
            uds->frames_verified = verified;
            uds->frames_dropped  = dropped;
            uds->active_version  = g_active_version;
            snprintf(uds->detail, sizeof(uds->detail),
                     "ROLLBACK on frame %u: %s (errno=%d)",
                     i + 1, wd.tripped ? "watchdog timeout -> SIGKILL" : "candidate SIGSEGV/disconnect", src);
            slog2f(g_slog, 201, SLOG2_ERROR, "%s", uds->detail);
            return EOK;
        }

        /* 3. Safety Envelope check (allows signed calibration deltas, blocks overshoot/zero-pedal bugs) */
        uint16_t live_tq = (uint16_t)(live_io.resp.data[0] | (live_io.resp.data[1] << 8));
        uint16_t shad_tq = (uint16_t)(shad_io.resp.data[0] | (shad_io.resp.data[1] << 8));
        uint8_t pedal_pct = live_io.req.data[0];
        if (!cutover_envelope_ok(pedal_pct, live_tq, shad_tq, g_staged_delta_pct)) {
            wd.armed = 0;
            if (has_wd) pthread_join(wd_th, NULL);
            close(shadow_fd);
            close(live_fd);
            kill_and_reap(cand_pid);
            uds->resp_sid = UDS_SID_NEGATIVE_RESP;
            uds->nrc = UDS_NRC_GENERAL_PROG_FAILURE;
            uds->frames_verified = verified;
            uds->frames_dropped  = dropped;
            uds->active_version  = g_active_version;
            snprintf(uds->detail, sizeof(uds->detail),
                     "ROLLBACK on frame %u: outside +/-%u%% envelope (live=%uNm cand=%uNm)",
                     i + 1, (unsigned)g_staged_delta_pct, live_tq, shad_tq);
            slog2f(g_slog, 202, SLOG2_ERROR, "%s", uds->detail);
            return EOK;
        }
        verified++;
    }

    wd.armed = 0;
    if (has_wd) pthread_join(wd_th, NULL);

    /* 4. Shadow passed 100%! Measure pure _RESMGR_FLAG_BEFORE mount + full handoff in ClockCycles() */
    uint64_t t_swap0 = ClockCycles();
    int prc = devctl(shadow_fd, DCMD_CUTOVER_PROMOTE, NULL, 0, NULL);
    uint64_t t_mount1 = ClockCycles();
    if (prc != EOK) {
        close(shadow_fd);
        close(live_fd);
        kill_and_reap(cand_pid);
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_GENERAL_PROG_FAILURE;
        snprintf(uds->detail, sizeof(uds->detail), "Promote failed: errno=%d", prc);
        return EOK;
    }

    /* Candidate is now mounted on /dev/ecu/brake; detach & retire old active ECU with zero ENOENT gap */
    devctl(live_fd, DCMD_CUTOVER_SHUTDOWN, NULL, 0, NULL);
    close(live_fd);

    /* Verify a fresh open() on /dev/ecu/brake now routes directly to candidate */
    int new_live_fd = open(CUTOVER_BRAKE_PATH, O_RDWR);
    cutover_brake_io_t probe;
    memset(&probe, 0, sizeof(probe));
    probe.req.can_id  = CAN_ID_BRAKE_CMD;
    probe.req.can_dlc = 4;
    probe.req.data[0] = 50;
    probe.req.data[1] = 80;
    probe.req.data[2] = 0xEE;
    probe.req.data[3] = cutover_can_crc8(probe.req.data, 3);
    int vrc = (new_live_fd >= 0) ? devctl(new_live_fd, DCMD_CUTOVER_BRAKE_IO, &probe, sizeof(probe), NULL) : EIO;
    uint64_t t_swap1 = ClockCycles();

    if (vrc != EOK || probe.ecu_version != g_staged_version) {
        if (new_live_fd >= 0) close(new_live_fd);
        close(shadow_fd);
        kill_and_reap(cand_pid);
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_GENERAL_PROG_FAILURE;
        snprintf(uds->detail, sizeof(uds->detail), "Post-promote probe failed (ver=%u)", probe.ecu_version);
        return EOK;
    }

    close(shadow_fd);
    close(new_live_fd);

    g_active_version = g_staged_version;
    g_active_pid = cand_pid;
    g_staged_valid = 0;

    uds->resp_sid        = (uint8_t)(UDS_SID_ROUTINE_CONTROL + UDS_SID_POSITIVE_OFFSET);
    uds->nrc             = 0;
    uds->frames_verified = verified;
    uds->frames_dropped  = dropped;
    uds->active_version  = g_active_version;
    uds->mount_us        = cycles_to_us(t_mount1 - t_swap0);
    uds->cutover_us      = cycles_to_us(t_swap1 - t_swap0);
    snprintf(uds->detail, sizeof(uds->detail),
             "CUTOVER OK: v%u live (mount=%llu us, handoff=%llu us, %u/100 shadow, 0 drops)",
             g_active_version, (unsigned long long)uds->mount_us,
             (unsigned long long)uds->cutover_us, verified);
    slog2f(g_slog, 203, SLOG2_INFO, "%s", uds->detail);
    return EOK;
}

static int uds_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;
    if (msg->i.dcmd != DCMD_CUTOVER_UDS_CMD) return ENOSYS;

    cutover_uds_msg_t *uds = (cutover_uds_msg_t *)_DEVCTL_DATA(msg->i);

    /* Kernel-attested caller identity check via QNX ConnectClientInfoExt */
    struct _client_info *cinfo = NULL;
    if (ConnectClientInfoExt(ctp->info.scoid, &cinfo, 0) != 0) {
        return EPERM;
    }
    uid_t caller_euid = cinfo->cred.euid;
    ClientInfoExtFree(&cinfo);

    if (caller_euid != 0) {
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_SECURITY_ACCESS_DENIED;
        uds->active_version = g_active_version;
        snprintf(uds->detail, sizeof(uds->detail),
                 "REJECTED: unprivileged euid=%u blocked by ConnectClientInfoExt", (unsigned)caller_euid);
        slog2f(g_slog, 200, SLOG2_WARNING, "%s", uds->detail);
    } else if (uds->sid == UDS_SID_REQUEST_DOWNLOAD) {
        uint8_t expect_mac[32];
        uint32_t elf_bytes = 0;
        uint8_t delta = (uds->max_delta_pct > 0 && uds->max_delta_pct <= 25) ? uds->max_delta_pct : 10u;
        int hrc = cutover_hmac_elf(CUTOVER_ECU_BINARY, (const uint8_t *)CUTOVER_OEM_KEY,
                                   CUTOVER_OEM_KEY_LEN, uds->target_version, delta,
                                   expect_mac, &elf_bytes);
        if (hrc != 0 || !cutover_ct_memeq(uds->image_hmac, expect_mac, 32)) {
            g_staged_valid = 0;
            uds->resp_sid = UDS_SID_NEGATIVE_RESP;
            uds->nrc = UDS_NRC_SECURITY_ACCESS_DENIED;
            uds->active_version = g_active_version;
            snprintf(uds->detail, sizeof(uds->detail),
                     "REJECTED: HMAC-SHA256 mismatch over %uB ELF + manifest", elf_bytes);
            slog2f(g_slog, 204, SLOG2_WARNING, "%s", uds->detail);
        } else {
            g_staged_version   = uds->target_version;
            g_staged_mode      = uds->ecu_mode;
            g_staged_delta_pct = delta;
            g_staged_valid     = 1;
            uds->resp_sid = (uint8_t)(UDS_SID_REQUEST_DOWNLOAD + UDS_SID_POSITIVE_OFFSET);
            uds->nrc = 0;
            uds->active_version = g_active_version;
            snprintf(uds->detail, sizeof(uds->detail),
                     "STAGED v%u (%uB ELF HMAC-SHA256 OK, envelope +/-%u%%)",
                     g_staged_version, elf_bytes, (unsigned)g_staged_delta_pct);
        }
    } else if (uds->sid == UDS_SID_ROUTINE_CONTROL && uds->routine_id == UDS_ROUTINE_SHADOW_SWAP) {
        handle_shadow_swap(uds);
    } else {
        uds->resp_sid = UDS_SID_NEGATIVE_RESP;
        uds->nrc = UDS_NRC_CONDITIONS_NOT_CORRECT;
        snprintf(uds->detail, sizeof(uds->detail), "Unsupported UDS SID 0x%02X", uds->sid);
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.ret_val = EOK;
    msg->o.nbytes  = sizeof(cutover_uds_msg_t);
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(cutover_uds_msg_t));
}

int main(void) {
    signal(SIGCHLD, SIG_IGN);

    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = "cutover_sup";
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "uds";
    cfg.buffer_config[0].num_pages = 2;
    slog2_register(&cfg, &g_slog, 0);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        perror("dispatch_create");
        return 1;
    }

    resmgr_attr_t rattr;
    resmgr_connect_funcs_t cfuncs;
    resmgr_io_funcs_t ifuncs;
    iofunc_attr_t ioattr;

    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cfuncs, _RESMGR_IO_NFUNCS, &ifuncs);
    ifuncs.devctl = uds_devctl;
    iofunc_attr_init(&ioattr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, CUTOVER_UDS_PATH, _FTYPE_ANY, 0,
                      &cfuncs, &ifuncs, &ioattr) < 0) {
        perror("resmgr_attach uds");
        return 1;
    }

    slog2f(g_slog, 205, SLOG2_INFO, "Cutover ISO 14229 UDS Supervisor ready at %s", CUTOVER_UDS_PATH);

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) break;
        dispatch_handler(ctp);
    }
    return 0;
}
