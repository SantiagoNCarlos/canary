/*
 * cnry.c - see cnry.h and host/train/export_cnry.py for the format.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cnry.h"

#include <math.h>
#include <string.h>

#include "crc.h"

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rdf(const uint8_t *p)
{
    uint32_t u = rd32(p);
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

/* Read n little-endian float32 values, failing on NaN/inf. */
static int rdfv(const uint8_t **p, const uint8_t *end, float *dst, size_t n)
{
    if ((size_t)(end - *p) < 4 * n) return CNRY_E_SHORT;
    for (size_t i = 0; i < n; i++) {
        dst[i] = rdf(*p + 4 * i);
        if (!isfinite(dst[i])) return CNRY_E_VALUES;
    }
    *p += 4 * n;
    return CNRY_OK;
}

int cnry_parse(const uint8_t *buf, size_t len, int expect_in, int expect_out, cnry_model_t *m)
{
    memset(m, 0, sizeof *m);
    if (len < 12) return CNRY_E_SHORT;
    if (memcmp(buf, "CNRY", 4) != 0) return CNRY_E_MAGIC;
    m->crc = rd32(buf + len - 4);
    if (crc32_ieee(buf, len - 4) != m->crc) return CNRY_E_CRC;
    if (rd16(buf + 4) != CNRY_FORMAT_VERSION) return CNRY_E_VERSION;
    m->n_layers = rd16(buf + 6);
    if (m->n_layers < 1 || m->n_layers > CNRY_MAX_LAYERS) return CNRY_E_DIMS;

    const uint8_t *p = buf + 8;
    const uint8_t *end = buf + len - 4;
    const size_t L = m->n_layers;
    if ((size_t)(end - p) < 2 * (L + 1) + L) return CNRY_E_SHORT;
    for (size_t i = 0; i <= L; i++) {
        m->dims[i] = rd16(p + 2 * i);
        if (m->dims[i] < 1 || m->dims[i] > CNRY_MAX_DIM) return CNRY_E_DIMS;
    }
    p += 2 * (L + 1);
    if (m->dims[0] != expect_in || m->dims[L] != expect_out) return CNRY_E_DIMS;
    for (size_t i = 0; i < L; i++) {
        m->act[i] = p[i];
        if (m->act[i] != CNRY_ACT_LINEAR && m->act[i] != CNRY_ACT_TANH) return CNRY_E_VALUES;
    }
    p += L;

    int r;
    if ((r = rdfv(&p, end, m->in_mean, m->dims[0])) != CNRY_OK) return r;
    if ((r = rdfv(&p, end, m->in_std, m->dims[0])) != CNRY_OK) return r;
    for (size_t i = 0; i < m->dims[0]; i++)
        if (!(m->in_std[i] > 0.0f)) return CNRY_E_VALUES;
    if ((r = rdfv(&p, end, &m->out_scale, 1)) != CNRY_OK) return r;
    for (size_t i = 0; i < L; i++) {
        if ((r = rdfv(&p, end, m->W[i], (size_t)m->dims[i + 1] * m->dims[i])) != CNRY_OK) return r;
        if ((r = rdfv(&p, end, m->b[i], m->dims[i + 1])) != CNRY_OK) return r;
    }
    if (p != end) return CNRY_E_SHORT; /* trailing bytes: layout mismatch */
    return CNRY_OK;
}

double cnry_eval(const cnry_model_t *m, const double *x)
{
    float a[CNRY_MAX_DIM], h[CNRY_MAX_DIM];
    for (int i = 0; i < m->dims[0]; i++) a[i] = ((float)x[i] - m->in_mean[i]) / m->in_std[i];
    for (int l = 0; l < m->n_layers; l++) {
        const int nin = m->dims[l], nout = m->dims[l + 1];
        const float *W = m->W[l];
        for (int o = 0; o < nout; o++) {
            float z = m->b[l][o];
            for (int i = 0; i < nin; i++) z += W[o * nin + i] * a[i];
            h[o] = (m->act[l] == CNRY_ACT_TANH) ? tanhf(z) : z;
        }
        memcpy(a, h, sizeof(float) * (size_t)nout);
    }
    return (double)m->out_scale * (double)a[0];
}

const char *cnry_strerror(int err)
{
    switch (err) {
    case CNRY_OK: return "ok";
    case CNRY_E_SHORT: return "truncated or malformed layout";
    case CNRY_E_MAGIC: return "bad magic";
    case CNRY_E_VERSION: return "unsupported format version";
    case CNRY_E_DIMS: return "unsupported dimensions";
    case CNRY_E_CRC: return "CRC-32 mismatch";
    case CNRY_E_VALUES: return "invalid values";
    default: return "unknown error";
    }
}
