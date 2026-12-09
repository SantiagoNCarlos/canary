/*
 * cnry.h - loader and inference for the .cnry MLP format (AI-2, AI-3).
 * The layout is documented in host/train/export_cnry.py.
 *
 * The model lives in a fixed-size struct (no allocation); cnry_eval() is
 * bounded and allocation-free, so it can run inside a real-time loop.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_CNRY_H
#define CANARY_CNRY_H

#include <stddef.h>
#include <stdint.h>

#define CNRY_MAX_LAYERS 4
#define CNRY_MAX_DIM 64
#define CNRY_FORMAT_VERSION 1

enum { CNRY_ACT_LINEAR = 0, CNRY_ACT_TANH = 1 };

enum cnry_err {
    CNRY_OK = 0,
    CNRY_E_SHORT = -1,   /* buffer too small for the declared layout */
    CNRY_E_MAGIC = -2,
    CNRY_E_VERSION = -3,
    CNRY_E_DIMS = -4,    /* too many layers / too wide / wrong input or output size */
    CNRY_E_CRC = -5,
    CNRY_E_VALUES = -6,  /* NaN/inf weights or a non-positive std */
};

typedef struct {
    uint16_t n_layers;
    uint16_t dims[CNRY_MAX_LAYERS + 1];
    uint8_t act[CNRY_MAX_LAYERS];
    float in_mean[CNRY_MAX_DIM];
    float in_std[CNRY_MAX_DIM];
    float out_scale;
    float W[CNRY_MAX_LAYERS][CNRY_MAX_DIM * CNRY_MAX_DIM];
    float b[CNRY_MAX_LAYERS][CNRY_MAX_DIM];
    uint32_t crc;
} cnry_model_t;

/* Validate and load. expect_in / expect_out: required input/output sizes. */
int cnry_parse(const uint8_t *buf, size_t len, int expect_in, int expect_out, cnry_model_t *m);

/* Run the network on x (dims[0] values). Returns out_scale * output[0]. */
double cnry_eval(const cnry_model_t *m, const double *x);

const char *cnry_strerror(int err);

#endif /* CANARY_CNRY_H */
