/* Deterministic animation timing, with no display or wall clock. */
#include "../src/cui_internal.h"
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "motion line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static float sample(cui_ctx *ui, int hz, float bounce) {
    cui_spring s = {0};
    ui->step = 1.0f / (float)hz;
    for (int i = 0; i < hz / 10; ++i) cui__spring(ui, &s, 1, .26f, bounce);
    return s.x;
}

int main(void) {
    static cui_ctx ctx;
    cui_ctx *ui = &ctx;
    ui->frame = 10;
    ui->theme.motion = 1;
    CHECK(!ui->smooth_motion);
    cui_set_smooth_motion(ui, true);
    for (int i = 0; i < 3; ++i) {
        float b = (float)i * .12f;
        CHECK(fabsf(sample(ui,60,b) - sample(ui,120,b)) < .0001f);
        CHECK(fabsf(sample(ui,60,b) - sample(ui,240,b)) < .0001f);
    }
    ui->step = 1.0f / 120.0f;
    double pos = 1000000000.0, target = pos + 60;
    float v = 0;
    for (int i = 0; i < 60; ++i) {
        ui->animating = false;
        double next = cui__glide_step(ui, pos, target, &v);
        CHECK(next >= pos && next <= target);
        if (!i) CHECK(next > pos && next < target);
        pos = next;
    }
    CHECK(pos == target && v == 0 && !ui->animating);
    pos = cui__glide_step(ui, 0, 100, &v);
    CHECK(cui__glide_step(ui, pos, 0, &v) < pos);
    ui->theme.motion = 0;
    CHECK(cui__glide_step(ui, 0, 100, &v) == 100 && v == 0);
    CHECK(sample(ui,60,0) == 1);
    cui_set_smooth_motion(ui,false);
    CHECK(!ui->smooth_motion);
    return 0;
}
