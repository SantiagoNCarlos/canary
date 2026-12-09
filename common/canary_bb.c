/*
 * canary_bb.c - black box ring and hash chain, see canary_bb.h.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canary_bb.h"

#include <stddef.h>
#include <string.h>

#include "sha256.h"

_Static_assert(sizeof(canary_bb_rec_t) == 256, "black box record must be 256 bytes");
_Static_assert(offsetof(canary_bb_rec_t, hash) == 224, "hash at the end");
_Static_assert(sizeof(canary_bb_dump_t) == 112, "dump header must be 112 bytes");

static const char GENESIS[] = "canary black box";

void bb_hash(const canary_bb_rec_t *r, uint8_t out[32])
{
    sha256(r, offsetof(canary_bb_rec_t, hash), out);
}

void bb_init(canary_bb_t *bb, uint32_t n)
{
    bb->magic = 0;
    atomic_thread_fence(memory_order_release);
    bb->version = BB_VERSION;
    bb->rec_size = (uint32_t)sizeof(canary_bb_rec_t);
    bb->n = n;
    atomic_store(&bb->head, 0);
    sha256(GENESIS, sizeof GENESIS - 1, bb->genesis);
    for (uint32_t i = 0; i < n; i++) bb->rec[i].seq = BB_SEQ_INVALID;
    atomic_thread_fence(memory_order_release);
    bb->magic = BB_MAGIC;
}

int bb_valid(const canary_bb_t *bb, uint32_t n)
{
    return bb->magic == BB_MAGIC && bb->version == BB_VERSION && bb->rec_size == sizeof(canary_bb_rec_t) &&
           bb->n == n;
}

void bb_last_hash(const canary_bb_t *bb, uint8_t out[32])
{
    uint64_t h = atomic_load(&bb->head);
    canary_bb_rec_t r;
    if (h > 0 && bb_read(bb, h - 1, &r) == 0) {
        memcpy(out, r.hash, 32);
    } else {
        memcpy(out, bb->genesis, 32);
    }
}

void bb_append(canary_bb_t *bb, canary_bb_rec_t *r, uint8_t prev_hash[32])
{
    uint64_t seq = atomic_load_explicit(&bb->head, memory_order_relaxed);
    r->seq = seq;
    memcpy(r->prev_hash, prev_hash, 32);
    bb_hash(r, r->hash);
    memcpy(prev_hash, r->hash, 32);

    canary_bb_rec_t *slot = &bb->rec[seq % bb->n];
    /* invalidate, fill, then publish the seq and the new head */
    atomic_store_explicit((_Atomic uint64_t *)&slot->seq, BB_SEQ_INVALID, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    memcpy((uint8_t *)slot + sizeof slot->seq, (const uint8_t *)r + sizeof r->seq, sizeof *r - sizeof r->seq);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit((_Atomic uint64_t *)&slot->seq, seq, memory_order_relaxed);
    atomic_store_explicit(&bb->head, seq + 1, memory_order_release);
}

int bb_read(const canary_bb_t *bb, uint64_t seq, canary_bb_rec_t *out)
{
    uint64_t head = atomic_load_explicit((_Atomic uint64_t *)&bb->head, memory_order_acquire);
    if (seq >= head || head - seq > bb->n) return -1;
    const canary_bb_rec_t *slot = &bb->rec[seq % bb->n];
    uint64_t a = atomic_load_explicit((_Atomic uint64_t *)&slot->seq, memory_order_acquire);
    if (a != seq) return -1;
    memcpy(out, slot, sizeof *out);
    atomic_thread_fence(memory_order_acquire);
    uint64_t b = atomic_load_explicit((_Atomic uint64_t *)&slot->seq, memory_order_relaxed);
    return (b == seq && out->seq == seq) ? 0 : -1;
}
