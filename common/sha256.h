/*
 * sha256.h - SHA-256 (FIPS 180-4), pure C11, no allocation. Used for the
 * black box hash chain (BB-1); host-tested against known vectors.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_SHA256_H
#define CANARY_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[8];
    uint64_t len;  /* bytes hashed so far */
    uint8_t buf[64];
    size_t n;      /* bytes in buf */
} sha256_t;

void sha256_init(sha256_t *s);
void sha256_update(sha256_t *s, const void *data, size_t len);
void sha256_final(sha256_t *s, uint8_t out[32]);
void sha256(const void *data, size_t len, uint8_t out[32]);

#endif /* CANARY_SHA256_H */
