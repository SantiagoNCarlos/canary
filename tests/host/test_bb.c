/*
 * test_bb - host tests for common/sha256.c and common/canary_bb.c (BB-1, TST-1).
 *
 *   test_bb                    SHA-256 known answers, ring append/read/wrap,
 *                              chain linkage
 *   test_bb --dump out.bin N   write a dump of a chain of N records (with a
 *                              few events) for test_bb.py / host/bbverify.py
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canary_bb.h"
#include "sha256.h"

static int failures;
#define CHECK(c, ...)                                                    \
    do {                                                                 \
        if (!(c)) {                                                      \
            failures++;                                                  \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);         \
            fprintf(stderr, __VA_ARGS__);                                \
            fprintf(stderr, "\n");                                       \
        }                                                                \
    } while (0)

static void hex(const uint8_t *h, char *out)
{
    for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", h[i]);
}

static void kat(const char *msg, size_t len, const char *want)
{
    uint8_t h[32];
    char s[65];
    sha256(msg, len, h);
    hex(h, s);
    CHECK(strcmp(s, want) == 0, "sha256(%.20s...) = %s", msg, s);
}

static canary_bb_t *make_ring(uint32_t n)
{
    canary_bb_t *bb = calloc(1, BB_SHM_SIZE(n));
    bb_init(bb, n);
    return bb;
}

static void fill(canary_bb_rec_t *r, uint64_t i)
{
    memset(r, 0, sizeof *r);
    r->tick = i;
    r->t_ns = 1000000000ull + i * 10000000ull;
    r->type = (i % 50 == 7) ? BB_REC_EVENT : BB_REC_TICK;
    r->mode = (uint32_t)(i / 100 % 3);
    r->x[2] = 0.001 * (double)(i % 17);
    r->u_applied = -0.5 + 0.01 * (double)(i % 100);
    strcpy(r->active_ver, "v2");
    if (r->type == BB_REC_EVENT) {
        r->ev.tick = i;
        r->ev.type = CANARY_EV_HAM;
        r->ev.bits = 1;
        strcpy(r->ev.ver, "v2");
    }
}

static void self_checks(void)
{
    kat("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    kat("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const char *m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    kat(m448, strlen(m448), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    {
        static char a[1000000];
        memset(a, 'a', sizeof a);
        kat(a, sizeof a, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    }
    /* streaming == one shot, across block boundaries */
    {
        uint8_t h1[32], h2[32];
        char buf[300];
        for (int i = 0; i < 300; i++) buf[i] = (char)i;
        sha256(buf, sizeof buf, h1);
        sha256_t s;
        sha256_init(&s);
        sha256_update(&s, buf, 63);
        sha256_update(&s, buf + 63, 2);
        sha256_update(&s, buf + 65, 235);
        sha256_final(&s, h2);
        CHECK(memcmp(h1, h2, 32) == 0, "streaming sha256");
    }

    /* ring: append past wrap-around, read back, chain linkage */
    const uint32_t n = 8;
    canary_bb_t *bb = make_ring(n);
    CHECK(bb_valid(bb, n), "valid ring");
    uint8_t prev[32];
    bb_last_hash(bb, prev);
    CHECK(memcmp(prev, bb->genesis, 32) == 0, "empty ring: last hash = genesis");
    canary_bb_rec_t r, a, b;
    for (uint64_t i = 0; i < 20; i++) {
        fill(&r, i);
        bb_append(bb, &r, prev);
    }
    CHECK(atomic_load(&bb->head) == 20, "head 20");
    CHECK(bb_read(bb, 11, &a) == -1, "seq 11 overwritten");
    CHECK(bb_read(bb, 20, &a) == -1, "seq 20 not written yet");
    int linked = 1;
    for (uint64_t s = 12; s < 20; s++) {
        CHECK(bb_read(bb, s, &a) == 0 && a.seq == s && a.tick == s, "read seq %llu", (unsigned long long)s);
        uint8_t h[32];
        bb_hash(&a, h);
        CHECK(memcmp(h, a.hash, 32) == 0, "hash of %llu", (unsigned long long)s);
        if (s > 12) {
            bb_read(bb, s - 1, &b);
            if (memcmp(a.prev_hash, b.hash, 32) != 0) linked = 0;
        }
    }
    CHECK(linked, "prev_hash links each record to its predecessor");
    uint8_t last[32];
    bb_last_hash(bb, last);
    CHECK(memcmp(last, prev, 32) == 0, "last hash = the writer's running hash (a restart continues the chain)");
    /* a changed byte breaks the record's hash */
    bb_read(bb, 15, &a);
    a.u_applied += 1e-9;
    uint8_t h[32];
    bb_hash(&a, h);
    CHECK(memcmp(h, a.hash, 32) != 0, "a changed value breaks the hash");
    free(bb);
}

static int dump(const char *path, uint32_t count)
{
    canary_bb_t *bb = make_ring(count);
    uint8_t prev[32];
    bb_last_hash(bb, prev);
    canary_bb_rec_t r;
    for (uint64_t i = 0; i < count; i++) {
        fill(&r, i);
        bb_append(bb, &r, prev);
    }
    canary_bb_dump_t hd;
    memset(&hd, 0, sizeof hd);
    hd.magic = BB_DUMP_MAGIC;
    hd.version = BB_VERSION;
    hd.rec_size = sizeof(canary_bb_rec_t);
    hd.count = count;
    hd.first_seq = 0;
    strcpy(hd.reason, "test");
    memcpy(hd.genesis, bb->genesis, 32);
    FILE *f = fopen(path, "wb");
    if (!f) return 2;
    fwrite(&hd, sizeof hd, 1, f);
    fwrite(bb->rec, sizeof(canary_bb_rec_t), count, f);
    fclose(f);
    free(bb);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "--dump") == 0) return dump(argv[2], (uint32_t)atoi(argv[3]));
    self_checks();
    if (failures) {
        fprintf(stderr, "test_bb: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_bb: SHA-256 known answers ok, ring and hash chain ok\n");
    return 0;
}
