#include "fuel_gauge.h"
#include <assert.h>
static void sample_for(fuel_gauge *g, unsigned seconds, int mv, bool charging, bool driving)
{
    for (unsigned i = 0; i < seconds; i++) fuel_sample(g, mv, charging, driving);
}

static void test_learning(void)
{
    fuel_gauge g = {0};
    for (int cycle = 0; cycle < 12; cycle++) {
        sample_for(&g, 120, 3700, false, true);
        sample_for(&g, 45, 3800, false, false);
        sample_for(&g, 120, 3880, true, false);
        sample_for(&g, 45, 3800, false, false);
    }
    assert(g.profile.drive_sag_mv >= 95 && g.profile.drive_sag_mv <= 100);
    assert(g.profile.charge_lift_mv >= 75 && g.profile.charge_lift_mv <= 80);
    int parked = g.percent;
    sample_for(&g, 300, 3700, false, true);
    assert(g.percent >= parked - 3 && g.percent <= parked + 3);
    sample_for(&g, 400, 3400, false, true);
    assert(g.critical);
    fuel_sample(&g, -1, false, false);
    assert(!g.count && g.profile.drive_sag_mv >= 95);

    fuel_gauge noisy = {0};
    sample_for(&noisy, 12, 3700, false, true);
    sample_for(&noisy, 44, 3800, false, false);
    fuel_sample(&noisy, 3830, false, false);
    assert(!noisy.profile.drive_sag_mv);
    sample_for(&noisy, 5, 3700, false, true);
    sample_for(&noisy, 45, 3800, false, false);
    assert(!noisy.profile.drive_sag_mv);
}

int main(void)
{
    test_learning();
    fuel_gauge g = {0};
    for (int i = 0; i < 5; i++) fuel_sample(&g, 3790, false, false);
    assert(g.count == 5 && g.percent == 50);
    fuel_sample(&g, 3350, false, true);
    assert(g.percent >= 45 && !g.low);
    for (int i = 0; i < 400; i++) fuel_sample(&g, 3380, false, false);
    assert(g.critical && g.low);
    for (int i = 0; i < 600; i++) fuel_sample(&g, 4200, true, false);
    assert(g.percent == 95);
    fuel_sample(&g, -1, false, false);
    assert(!g.count);
    fuel_sample(&g, 4200, false, false);
    assert(g.percent == 100 && !g.low);
}
