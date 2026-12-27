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
    ui->scale = 1.25f;
    CHECK(cui__motion_pixel(ui, 7.25f) == 7.25f);
    cui_set_smooth_motion(ui, true);
    for (int i = 0; i < 5; ++i) {
        ui->scale = 1.0f + i * 0.25f;
        for (int j = -50; j <= 50; ++j) {
            float v = j * 0.17f, p = cui__motion_pixel(ui, v);
            CHECK(fabsf(p * ui->scale - roundf(p * ui->scale)) < 0.0001f);
            CHECK(fabsf(p - v) * ui->scale <= 0.5001f);
            CHECK(cui__motion_pixel(ui, p) == p);
        }
    }
    ui->scale = 1.0f;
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
    cui_scroll_motion axis = { 0 };
    pos = cui_scroll_advance(ui, &axis, 1e10, 48, 2e10);
    CHECK(pos > 1e10 && pos < 1e10 + 48);
    ++ui->frame;
    double back = cui_scroll_advance(ui, &axis, pos, -12, 2e10);
    CHECK(back < pos && axis.target == pos - 12);
    ++ui->frame;
    CHECK(cui_scroll_advance(ui, &axis, 22, 0, 100) == 22);
    ++ui->frame;
    cui_input_scroll(ui, 0.5f, 0);
    CHECK(ui->precise_wheel && cui_scroll_advance(ui, &axis, 22, 11, 100) == 33);
    ui->precise_wheel = false;
    ++ui->frame;
    pos = cui_scroll_advance(ui, &axis, 33, 100, 40);
    CHECK(pos > 33 && pos < 40 && axis.target == 40);
    ++ui->frame;
    ++ui->typed_seq;
    CHECK(cui_scroll_advance(ui, &axis, pos, 0, 40) == pos);
    cui_reveal_motion pane = { 0 };
    CHECK(cui_reveal_step(ui, &pane, false) == 0);
    ++ui->frame;
    float open = cui_reveal_step(ui, &pane, true);
    CHECK(open > 0 && open < 1);
    ++ui->frame;
    CHECK(cui_reveal_step(ui, &pane, false) < open);
    for (int i = 0; i < 48; ++i) { ++ui->frame; cui_reveal_step(ui, &pane, true); }
    CHECK(pane.value == 1);
    ui->system_reduced = true;
    cui__sync_motion(ui);
    ++ui->frame;
    CHECK(ui->theme.motion == 0 && cui_reveal_step(ui, &pane, false) == 0);
    ui->system_reduced = false;
    cui__sync_motion(ui);
    CHECK(ui->theme.motion == 1);
    ui->theme.motion = 0;
    CHECK(cui__glide_step(ui, 0, 100, &v) == 100 && v == 0);
    CHECK(sample(ui,60,0) == 1);
    cui_set_smooth_motion(ui,false);
    CHECK(!ui->smooth_motion);
    return 0;
}
