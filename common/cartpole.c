/*
 * cartpole.c - see cartpole.h. Keep in sync with host/train/cartpole.py
 * (tests/host/test_cartpole.py checks they agree to < 1e-6 over 5 s).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include "cartpole.h"

#include <math.h>

#include "params.h"

void cp_params_default(cp_params_t *p)
{
    p->cart_mass = CANARY_PLANT_CART_MASS;
    p->pole_mass = CANARY_PLANT_POLE_MASS;
    p->half_length = CANARY_PLANT_HALF_LENGTH;
    p->gravity = CANARY_PLANT_GRAVITY;
}

void cp_deriv(const cp_params_t *p, const double x[CP_NX], double u, double dx[CP_NX])
{
    const double total = p->cart_mass + p->pole_mass;
    const double pml = p->pole_mass * p->half_length;
    const double s = sin(x[CP_TH]);
    const double c = cos(x[CP_TH]);
    const double thd = x[CP_THDOT];

    const double temp = (u + pml * thd * thd * s) / total;
    const double thacc = (p->gravity * s - c * temp) /
                         (p->half_length * (4.0 / 3.0 - p->pole_mass * c * c / total));
    const double xacc = temp - pml * thacc * c / total;

    dx[CP_X] = x[CP_XDOT];
    dx[CP_XDOT] = xacc;
    dx[CP_TH] = thd;
    dx[CP_THDOT] = thacc;
}

void cp_rk4_step(const cp_params_t *p, double x[CP_NX], double u, double h)
{
    double k1[CP_NX], k2[CP_NX], k3[CP_NX], k4[CP_NX], t[CP_NX];
    int i;

    cp_deriv(p, x, u, k1);
    for (i = 0; i < CP_NX; i++) t[i] = x[i] + 0.5 * h * k1[i];
    cp_deriv(p, t, u, k2);
    for (i = 0; i < CP_NX; i++) t[i] = x[i] + 0.5 * h * k2[i];
    cp_deriv(p, t, u, k3);
    for (i = 0; i < CP_NX; i++) t[i] = x[i] + h * k3[i];
    cp_deriv(p, t, u, k4);
    for (i = 0; i < CP_NX; i++) {
        x[i] += h / 6.0 * (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]);
    }
}

void cp_step(const cp_params_t *p, double x[CP_NX], double u, double dt, int substeps)
{
    const double h = dt / (double)substeps;
    for (int i = 0; i < substeps; i++) {
        cp_rk4_step(p, x, u, h);
    }
}
