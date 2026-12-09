/*
 * cartpole.h - nonlinear cart-pole dynamics and RK4 integration.
 *
 * Shared by target/plant_sim (the "real" world) and the supervisor's digital
 * twin, and mirrored exactly by host/train/cartpole.py. Pure C11, no OS calls,
 * no allocation, so it also builds on the host for tests.
 *
 * State x = [x, x_dot, theta, theta_dot], theta = 0 is upright, positive
 * force u pushes the cart towards +x. Model: classic Barto/Florian cart-pole
 * with a uniform pole of half-length l (frictionless).
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef CANARY_CARTPOLE_H
#define CANARY_CARTPOLE_H

#define CP_NX 4

enum { CP_X = 0, CP_XDOT = 1, CP_TH = 2, CP_THDOT = 3 };

typedef struct {
    double cart_mass;   /* M [kg] */
    double pole_mass;   /* m [kg] */
    double half_length; /* l [m] */
    double gravity;     /* g [m/s^2] */
} cp_params_t;

/* Fill with the values from common/params.json. */
void cp_params_default(cp_params_t *p);

/* dx = f(x, u). */
void cp_deriv(const cp_params_t *p, const double x[CP_NX], double u, double dx[CP_NX]);

/* One classic RK4 step of size h with u held constant. In place. */
void cp_rk4_step(const cp_params_t *p, double x[CP_NX], double u, double h);

/* Advance by dt using `substeps` RK4 steps (zero-order hold on u). In place. */
void cp_step(const cp_params_t *p, double x[CP_NX], double u, double dt, int substeps);

#endif /* CANARY_CARTPOLE_H */
