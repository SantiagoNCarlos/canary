/*
 * canary_bb.h - the black box (flight recorder), BB-1.
 *
 * A ring of fixed-size records in shared memory (/canary_bb), written only by
 * the supervisor's main thread: one TICK record per 10 ms tick and one EVENT
 * record per event (switch, verdict, promotion, rollback, HAM, ...). Records
 * form a SHA-256 hash chain:
 *
 *     rec.hash = SHA-256(rec without its hash field)      (prev_hash included)
 *     rec.prev_hash = hash of the record with seq - 1
 *
 * so any change to a stored record, or a removed or reordered one, breaks the
 * chain (host/bbverify.py). The ring lives in shared memory, so it outlives a
 * crash of the supervisor: the blackbox process dumps it, and a restarted
 * supervisor continues the same chain.
 *
 * Concurrency (single writer, any number of readers, no lock): the writer marks
 * the slot invalid (seq = BB_SEQ_INVALID), fills it, sets seq last and then
 * advances head; a reader copies a slot and accepts it only if seq is the one
 * it expects before and after the copy.
 *
 * Pure C11 (no QNX headers) so the host tests can use it. All integers are
 * little-endian (x86_64 target, x86_64 host).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_BB_H
#define CANARY_BB_H

#include <stdatomic.h>
#include <stdint.h>

#include "canary_shm.h"

#define BB_MAGIC 0x31424243u /* "CBB1" */
#define BB_VERSION 1
#define BB_RECORDS 65536u    /* ~11 min at 100 Hz */
#define BB_SEQ_INVALID UINT64_MAX

enum bb_rec_type {
    BB_REC_TICK = 1,
    BB_REC_EVENT = 2,
    BB_REC_START = 3, /* a supervisor (re)started; the chain continues */
};

/* BB_REC_START: viol = BB_START_RESTARTED when HAM restarted the supervisor
 * after the previous one died (the blackbox process dumps the records before it). */
#define BB_START_RESTARTED 1u

/* 256 bytes. The layout is mirrored by host/bbverify.py. */
typedef struct {
    uint64_t seq;            /* position in the chain, 0-based */
    uint64_t tick;           /* supervisor tick */
    uint64_t t_ns;           /* CLOCK_MONOTONIC */
    uint32_t type;           /* enum bb_rec_type */
    uint32_t mode;           /* enum canary_mode */
    uint32_t viol;           /* CANARY_V_* bits of the active model's output this tick */
    uint32_t guilty;         /* the subset blamed */
    uint32_t ai_rtt_us;
    uint32_t wake_late_us;
    char active_ver[16];
    char shadow_ver[16];
    double x[4];
    double u_ai, u_shadow, u_safe, u_applied;
    canary_event_t ev;       /* BB_REC_EVENT: the event (40 bytes) */
    uint32_t ai_service_us;      /* time inside ctrl_ai for this tick's request (0: no reply) */
    uint32_t ai_prev_service_us; /* ... and for the previous request, as reported in this reply
                                  * (after a timeout: how long the late request really took) */
    uint8_t prev_hash[32];
    uint8_t hash[32];
} canary_bb_rec_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t rec_size;
    uint32_t n;              /* records in the ring */
    _Atomic uint64_t head;   /* seq of the next record to write */
    uint8_t genesis[32];     /* prev_hash of record 0 */
    uint8_t reserved[16];
    canary_bb_rec_t rec[];   /* n records */
} canary_bb_t;

#define BB_SHM_SIZE(n) (sizeof(canary_bb_t) + (size_t)(n) * sizeof(canary_bb_rec_t))

/* Dump file written by the blackbox process (BB-2): this header, then
 * `count` consecutive records starting at `first_seq`. */
#define BB_DUMP_MAGIC 0x31444243u /* "CBD1" */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t rec_size;
    uint32_t count;
    uint64_t first_seq;
    uint64_t t_ns;         /* when the dump was written */
    char reason[24];       /* "event:ROLLBACK", "supervisor-lost", "periodic" */
    uint8_t genesis[32];   /* the ring's genesis (first record of the chain) */
    uint8_t reserved[24];
} canary_bb_dump_t;        /* 112 bytes */

/* Initialize an empty ring (genesis = SHA-256("canary black box")). */
void bb_init(canary_bb_t *bb, uint32_t n);

/* 1 if the mapped ring has the right magic/version/sizes. */
int bb_valid(const canary_bb_t *bb, uint32_t n);

/* Hash of the record that will be the predecessor of the next one. */
void bb_last_hash(const canary_bb_t *bb, uint8_t out[32]);

/* Append: sets seq, prev_hash and hash of *r (the caller fills the rest),
 * stores it and advances head. Bounded: one SHA-256 of 224 bytes. */
void bb_append(canary_bb_t *bb, canary_bb_rec_t *r, uint8_t prev_hash[32]);

/* Copy record `seq` into *out. 0 if it was consistent and still in the ring. */
int bb_read(const canary_bb_t *bb, uint64_t seq, canary_bb_rec_t *out);

/* SHA-256 of a record without its hash field. */
void bb_hash(const canary_bb_rec_t *r, uint8_t out[32]);

#endif /* CANARY_BB_H */
