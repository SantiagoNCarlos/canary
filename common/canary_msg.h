/*
 * canary_msg.h - message types exchanged over QNX message passing between
 * Canary processes, plus service names and the telemetry datagram.
 *
 * Every message starts with a uint16_t `type`, like the QNX _io_msg header,
 * so a server can reject system messages (type <= _IO_MAX = 0x1FF) before
 * looking at Canary messages. Canary types start at 0x4000.
 *
 * Pure C11 (no QNX headers) so host tests can include it.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_MSG_H
#define CANARY_MSG_H

#include <stdint.h>

/* Service names registered with name_attach() under /dev/name/local/. */
#define CANARY_NAME_PLANT      "canary/plant"
#define CANARY_NAME_ACTUATOR   "canary/actuator"
#define CANARY_NAME_CTRL_SAFE  "canary/ctrl_safe"
#define CANARY_NAME_SUPERVISOR "canary/supervisor"
#define CANARY_NAME_AI_PREFIX  "canary/ai/"
/* ISO-3: security type of every ctrl_ai process (image/secpol/canary.pol) */
#define CANARY_AI_SECTYPE      "canary_ai_t"
/* AI-5: fault injection into ctrl_ai (model_mgr's /dev/canary/fault sends a
 * signal): SIGUSR1 hang, SIGUSR2 clear (every fault), SIGSEGV crash, and these
 * real-time signals, as offsets from SIGRTMIN (slow carries its ms in
 * si_value, sent with sigqueue()) */
#define CANARY_FAULT_RT_OPEN_ACT 0
#define CANARY_FAULT_RT_NAN      1
#define CANARY_FAULT_RT_SPIKE    2
#define CANARY_FAULT_RT_SLOW     3
#define CANARY_FAULT_SPIKE_N     8.0  /* added to every answer: breaks the rate limit (V3) */
/* largest kick force accepted, N (model_mgr's /dev/canary/kick and plant_sim) */
#define CANARY_KICK_F_MAX 1000.0
#define CANARY_FAULT_SLOW_MAX_MS 1000

/* Shared memory objects (shm_open). */
#define CANARY_SHM_PLANT "/canary_plant"
#define CANARY_SHM_SUP   "/canary_sup"
#define CANARY_SHM_EVAL  "/canary_eval"
#define CANARY_SHM_BB    "/canary_bb"   /* black box ring (canary_bb.h) */

enum canary_msg_type {
    CANARY_MSG_BASE = 0x4000,
    CANARY_MSG_CTRL_REQ,   /* supervisor -> ctrl_safe / ctrl_ai: compute u for x */
    CANARY_MSG_ACT_CMD,    /* supervisor -> actuator_drv: apply u */
    CANARY_MSG_PLANT_CMD,  /* actuator_drv -> plant_sim: u_applied */
    CANARY_MSG_PLANT_KICK, /* anyone -> plant_sim: force impulse */
    CANARY_MSG_SUP_CMD,    /* model_mgr -> supervisor: lifecycle command (MM-2) */
    CANARY_MSG_PLANT_RESET, /* model_mgr -> plant_sim: back to the initial state, CRASHED cleared (PLT-5) */
};

/* Control modes (also used on the actuator link and in telemetry). */
enum canary_mode {
    CANARY_MODE_AI = 0,
    CANARY_MODE_SAFE = 1,
    CANARY_MODE_PROBATION = 2,
    CANARY_MODE_ESTOP = 3,
};

/* CANARY_MSG_CTRL_REQ flags */
#define CANARY_CTRL_F_TWIN 0x0001u /* request comes from a digital-twin rollout */

typedef struct {
    uint16_t type;  /* CANARY_MSG_CTRL_REQ */
    uint16_t flags; /* CANARY_CTRL_F_* */
    uint32_t seq;
    double x[4];
} canary_ctrl_req_t;

typedef struct {
    int32_t status; /* 0 = ok */
    uint32_t seq;   /* echo of the request */
    double u;
    /* diagnostics (ctrl_ai; 0 from other servers): time inside the server from
     * MsgReceive() returning to just before MsgReply(), for this request and
     * for the previous one, and the errno of the previous MsgReply() (non-zero
     * when the client had already given up: that request timed out) */
    uint32_t service_us;
    uint32_t prev_service_us;
    int32_t prev_reply_err;
    uint32_t reserved;
} canary_ctrl_rep_t;

typedef struct {
    uint16_t type; /* CANARY_MSG_ACT_CMD */
    uint16_t mode; /* enum canary_mode */
    uint32_t seq;
    double u;
} canary_act_cmd_t;

typedef struct {
    int32_t status; /* 0 = ok, otherwise errno of the downstream link */
    uint32_t seq;
    double u_applied;
} canary_act_rep_t;

typedef struct {
    uint16_t type; /* CANARY_MSG_PLANT_CMD */
    uint16_t mode;
    uint32_t seq;
    double u;
} canary_plant_cmd_t;

typedef struct {
    uint16_t type; /* CANARY_MSG_PLANT_KICK */
    uint16_t reserved;
    uint32_t duration_ms;
    double force;
} canary_plant_kick_t;

typedef struct {
    uint16_t type; /* CANARY_MSG_PLANT_RESET */
    uint16_t reserved;
} canary_plant_reset_t;

/* CANARY_MSG_SUP_CMD commands */
enum canary_sup_cmd {
    CANARY_SUP_CMD_SET_SHADOW = 1, /* evaluate canary/ai/<ver> in shadow (replaces the current shadow) */
    CANARY_SUP_CMD_ROLLBACK = 2,   /* manual rollback of the active model */
};

typedef struct {
    uint16_t type; /* CANARY_MSG_SUP_CMD */
    uint16_t cmd;  /* enum canary_sup_cmd */
    uint32_t reserved;
    char ver[16];  /* CANARY_VER_LEN, NUL-terminated */
} canary_sup_cmd_t;

typedef struct {
    int32_t status; /* 0 = ok, otherwise an errno */
    uint32_t reserved;
} canary_status_rep_t;

#endif /* CANARY_MSG_H */
