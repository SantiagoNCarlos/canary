/*
 * test_cartpole - host tests for common/cartpole.c (PLT-1, TST-1).
 *
 *   test_cartpole                      run the C self-checks
 *   test_cartpole --dump x xd th thd u_amp u_freq steps
 *       print the trajectory (one state per control tick, %.17g) with
 *       u_k = u_amp * sin(2*pi*u_freq*t_k); used by test_cartpole.py to compare
 *       against host/train/cartpole.py.
 *
 * SPDX-FileCopyrightText: 2026 Santiago Carlos
 * SPDX-License-Identifier: Apache-2.0
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cartpole.h"
#include "params.h"

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                   \
            fprintf(stderr, "\n");                          \
        }                                                   \
    } while (0)

static void run(const cp_params_t *p, double x[4], double amp, double freq, int steps, int dump)
{
    const double dt = CANARY_PLANT_CONTROL_DT;
    for (int k = 0; k < steps; k++) {
        double u = amp * sin(2.0 * M_PI * freq * (k * dt));
        cp_step(p, x, u, dt, CANARY_PLANT_SUBSTEPS);
        if (dump) {
            printf("%.17g %.17g %.17g %.17g\n", x[0], x[1], x[2], x[3]);
        }
    }
}

int main(int argc, char **argv)
{
    cp_params_t p;
    cp_params_default(&p);

    if (argc == 9 && strcmp(argv[1], "--dump") == 0) {
        double x[4] = {atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5])};
        run(&p, x, atof(argv[6]), atof(argv[7]), atoi(argv[8]), 1);
        return 0;
    }

    /* Upright equilibrium with u = 0 stays exactly at rest. */
    double x[4] = {0, 0, 0, 0};
    run(&p, x, 0.0, 0.0, 500, 0);
    CHECK(x[0] == 0 && x[1] == 0 && x[2] == 0 && x[3] == 0, "equilibrium drifted");

    /* Mirror symmetry: +theta and -theta give mirrored trajectories. */
    double a[4] = {0, 0, 0.05, 0}, b[4] = {0, 0, -0.05, 0};
    run(&p, a, 0.0, 0.0, 50, 0);
    run(&p, b, 0.0, 0.0, 50, 0);
    for (int i = 0; i < 4; i++) {
        CHECK(fabs(a[i] + b[i]) < 1e-12, "asymmetry in component %d", i);
    }

    /* With u = 0 and theta0 = 0.05 the pole falls (theta grows) and the cart
     * moves the opposite way. */
    CHECK(a[2] > 0.05, "pole did not fall: theta=%g", a[2]);
    CHECK(a[0] < 0, "cart should move against the fall: x=%g", a[0]);

    /* Pushing the cart +x tilts the pole backwards (theta decreases). */
    double c[4] = {0, 0, 0, 0};
    cp_step(&p, c, 5.0, CANARY_PLANT_CONTROL_DT, CANARY_PLANT_SUBSTEPS);
    CHECK(c[1] > 0 && c[3] < 0, "unexpected response to +u: xd=%g thd=%g", c[1], c[3]);

    if (failures == 0) printf("test_cartpole: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
