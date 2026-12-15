#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/neutrino.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <sys/procmgr.h>
#include <sys/slog2.h>
#include <sys/syspage.h>
#include "cutover_proto.h"

static uint32_t g_version = 1;
static uint32_t g_mode = ECU_MODE_V1_BASELINE;
static uint32_t g_frame_count = 0;
static volatile int g_running = 1;
static dispatch_t *g_dpp = NULL;
static int g_live_id = -1;
static int g_shadow_id = -1;
static resmgr_attr_t g_rattr;
static resmgr_connect_funcs_t g_cfuncs;
static resmgr_io_funcs_t g_ifuncs;
static iofunc_attr_t g_ioattr;
static slog2_buffer_t g_slog_buf = NULL;

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    int dcmd = msg->i.dcmd;
    void *data = _DEVCTL_DATA(msg->i);

    if (dcmd == DCMD_CUTOVER_BRAKE_IO) {
        cutover_brake_io_t *bio = (cutover_brake_io_t *)data;
        uint64_t t0 = ClockCycles();
        g_frame_count++;

        /* Adversarial test injections */
        if (g_mode == ECU_MODE_V2_CRASH && g_frame_count >= 3) {
            slog2f(g_slog_buf, 100, SLOG2_ERROR,
                   "ECU v%u injecting deliberate SIGSEGV on frame %u", g_version, g_frame_count);
            volatile int *boom = NULL;
            *boom = 0xDEAD;
        }
        if (g_mode == ECU_MODE_V2_HANG && g_frame_count >= 3) {
            slog2f(g_slog_buf, 101, SLOG2_ERROR,
                   "ECU v%u injecting deliberate infinite-loop hang on frame %u", g_version, g_frame_count);
            for (;;) {
                /* Simulate wedged firmware */
            }
        }

        if (bio->req.can_id != CAN_ID_BRAKE_CMD || bio->req.can_dlc < 4) {
            return EINVAL;
        }

        uint8_t pedal = bio->req.data[0];
        uint8_t speed = bio->req.data[1];
        uint8_t seq   = bio->req.data[2];
        uint8_t crc   = bio->req.data[3];
        if (crc != cutover_can_crc8(bio->req.data, 3)) {
            return EBADMSG;
        }

        uint16_t torque = cutover_compute_torque(pedal, speed);
        if (g_mode == ECU_MODE_V2_CALIB_PLUS5) {
            /* Real +5% wet-road calibration update (legitimate behavior change inside +/-10% envelope) */
            uint32_t t = ((uint32_t)torque * 105u) / 100u;
            torque = (t > CUTOVER_MAX_TORQUE) ? (uint16_t)CUTOVER_MAX_TORQUE : (uint16_t)t;
        } else if (g_mode == ECU_MODE_V2_BAD_MATH) {
            /* Inject +40% runaway torque overshoot bug (violates +/-10% safety envelope) */
            torque = (uint16_t)((torque * 14u) / 10u);
        }

        memset(&bio->resp, 0, sizeof(bio->resp));
        bio->resp.can_id  = CAN_ID_BRAKE_ACT;
        bio->resp.can_dlc = 6;
        bio->resp.data[0] = (uint8_t)(torque & 0xFFu);
        bio->resp.data[1] = (uint8_t)((torque >> 8) & 0xFFu);
        bio->resp.data[2] = seq;
        bio->resp.data[3] = (uint8_t)(g_version & 0xFFu);
        bio->resp.data[4] = (uint8_t)(g_mode & 0xFFu);
        bio->resp.data[5] = cutover_can_crc8(bio->resp.data, 5);
        bio->ecu_version  = g_version;
        bio->ecu_pid      = (uint32_t)getpid();
        bio->proc_cycles  = ClockCycles() - t0;

        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.ret_val = EOK;
        msg->o.nbytes  = sizeof(cutover_brake_io_t);
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(cutover_brake_io_t));
    }

    if (dcmd == DCMD_CUTOVER_PROMOTE) {
        /* Stack this candidate IN FRONT OF live v1 on /dev/ecu/brake using QNX _RESMGR_FLAG_BEFORE */
        if (g_live_id < 0) {
            g_live_id = resmgr_attach(g_dpp, &g_rattr, CUTOVER_BRAKE_PATH,
                                      _FTYPE_ANY, _RESMGR_FLAG_BEFORE,
                                      &g_cfuncs, &g_ifuncs, &g_ioattr);
            if (g_live_id < 0) {
                return errno;
            }
            slog2f(g_slog_buf, 102, SLOG2_INFO,
                   "ECU v%u PROMOTED onto %s with _RESMGR_FLAG_BEFORE (id=%d)",
                   g_version, CUTOVER_BRAKE_PATH, g_live_id);
        }
        /* Detach shadow path immediately so future v2->v3 swaps have a clean /dev/ecu/brake_shadow */
        if (g_shadow_id >= 0) {
            resmgr_detach(g_dpp, g_shadow_id, 0);
            g_shadow_id = -1;
        }
        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.ret_val = EOK;
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }

    if (dcmd == DCMD_CUTOVER_SHUTDOWN) {
        if (g_live_id >= 0) {
            resmgr_detach(g_dpp, g_live_id, 0);
            g_live_id = -1;
        }
        if (g_shadow_id >= 0) {
            resmgr_detach(g_dpp, g_shadow_id, 0);
            g_shadow_id = -1;
        }
        g_running = 0;
        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.ret_val = EOK;
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }

    return ENOSYS;
}

int main(int argc, char **argv) {
    const char *mount_path = CUTOVER_BRAKE_PATH;
    int cpu_pin = 0;

    if (argc >= 2) g_version = (uint32_t)atoi(argv[1]);
    if (argc >= 3) g_mode    = (uint32_t)atoi(argv[2]);
    if (argc >= 4) mount_path = argv[3];
    if (argc >= 5) cpu_pin   = atoi(argv[4]);

    /* Pin ECU to dedicated CPU core via QNX Bound Multiprocessing (BMP) */
    unsigned runmask = (1u << (cpu_pin & 1));
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)runmask);

    /* Register structured slog2 logging */
    slog2_buffer_set_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.buffer_set_name = "cutover_ecu";
    cfg.num_buffers = 1;
    cfg.verbosity_level = SLOG2_INFO;
    cfg.buffer_config[0].buffer_name = "ecu";
    cfg.buffer_config[0].num_pages = 1;
    slog2_register(&cfg, &g_slog_buf, 0);

    g_dpp = dispatch_create();
    if (!g_dpp) {
        perror("dispatch_create");
        return 1;
    }

    memset(&g_rattr, 0, sizeof(g_rattr));
    g_rattr.nparts_max = 1;
    g_rattr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &g_cfuncs, _RESMGR_IO_NFUNCS, &g_ifuncs);
    g_ifuncs.devctl = io_devctl;
    iofunc_attr_init(&g_ioattr, S_IFCHR | 0666, NULL, NULL);

    int id = resmgr_attach(g_dpp, &g_rattr, mount_path, _FTYPE_ANY, 0,
                           &g_cfuncs, &g_ifuncs, &g_ioattr);
    if (id < 0) {
        perror("resmgr_attach");
        return 1;
    }

    if (strcmp(mount_path, CUTOVER_BRAKE_PATH) == 0) {
        g_live_id = id;
    } else {
        g_shadow_id = id;
    }

    slog2f(g_slog_buf, 103, SLOG2_INFO,
           "ECU v%u (mode=%u, pid=%d, cpu=%d) attached at %s",
           g_version, g_mode, (int)getpid(), cpu_pin, mount_path);

    /* Drop unnecessary QNX root abilities (least-privilege ECU confinement) */
    procmgr_ability(0,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_REBOOT,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SPAWN,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SETUID,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SETGID,
        PROCMGR_AOP_LOCK | PROCMGR_AID_EOL);

    dispatch_context_t *ctp = dispatch_context_alloc(g_dpp);
    while (g_running) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }

    if (g_shadow_id >= 0) resmgr_detach(g_dpp, g_shadow_id, 0);
    if (g_live_id >= 0)   resmgr_detach(g_dpp, g_live_id, 0);
    return 0;
}
