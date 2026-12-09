/*
 * test_cnry - host tests for common/crc.c and common/cnry.c (AI-2, TST-1).
 *
 *   test_cnry                 CRC known-answer tests
 *   test_cnry --check FILE    load FILE; exit 0 if it validates, 3 otherwise
 *   test_cnry --eval FILE     load FILE, read "x xd th thd" lines on stdin,
 *                             print u per line (%.9g)
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cnry.h"
#include "crc.h"

static uint8_t g_buf[1 << 20];
static cnry_model_t g_model;

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return -100;
    }
    size_t n = fread(g_buf, 1, sizeof g_buf, f);
    fclose(f);
    return cnry_parse(g_buf, n, 4, 1, &g_model);
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--check") == 0) {
        int r = load(argv[2]);
        printf("%s: %s\n", argv[2], cnry_strerror(r));
        return r == CNRY_OK ? 0 : 3;
    }
    if (argc == 3 && strcmp(argv[1], "--eval") == 0) {
        int r = load(argv[2]);
        if (r != CNRY_OK) {
            fprintf(stderr, "%s: %s\n", argv[2], cnry_strerror(r));
            return 3;
        }
        double x[4];
        while (scanf("%lf %lf %lf %lf", &x[0], &x[1], &x[2], &x[3]) == 4) {
            printf("%.9g\n", cnry_eval(&g_model, x));
        }
        return 0;
    }

    int fail = 0;
    const char *v = "123456789";
    if (crc32_ieee(v, 9) != 0xCBF43926u) { fprintf(stderr, "FAIL crc32\n"); fail = 1; }
    if (crc8_07(v, 9) != 0xF4u) { fprintf(stderr, "FAIL crc8\n"); fail = 1; }
    if (crc32_ieee("", 0) != 0u) { fprintf(stderr, "FAIL crc32 empty\n"); fail = 1; }
    uint8_t junk[16] = "CNRY";
    if (cnry_parse(junk, sizeof junk, 4, 1, &g_model) == CNRY_OK) { fprintf(stderr, "FAIL junk accepted\n"); fail = 1; }
    if (!fail) printf("test_cnry: CRC known answers ok, junk rejected\n");
    return fail;
}
