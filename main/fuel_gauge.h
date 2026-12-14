#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint16_t drive_sag_mv, charge_lift_mv;
} fuel_profile;

enum fuel_phase { FUEL_PARKED, FUEL_DRIVING, FUEL_CHARGING, FUEL_MIXED };

typedef struct {
    fuel_profile profile;
    enum fuel_phase phase, pending;
    unsigned phase_seconds, rest_samples;
    double phase_mv;
    int before_rest, rest_min, rest_max, rest_sum;
    double filtered_mv;
    int percent;
    unsigned count;
    bool low, critical;
} fuel_gauge;

// Compare the end of a sustained load/charge with a stable parked voltage.
static inline void fuel_observe(fuel_gauge *g, enum fuel_phase phase, int mv)
{
    if (phase != g->phase) {
        g->pending = FUEL_PARKED;
        if (phase == FUEL_PARKED &&
            ((g->phase == FUEL_DRIVING && g->phase_seconds >= 10) ||
             (g->phase == FUEL_CHARGING && g->phase_seconds >= 120))) {
            g->pending = g->phase;
            g->before_rest = (int)(g->phase_mv + 0.5);
        }
        g->phase = phase;
        g->phase_seconds = g->rest_samples = 0;
    }
    g->phase_mv = g->phase_seconds ? (3 * g->phase_mv + mv) / 4 : mv;
    if (g->phase_seconds < 3600) g->phase_seconds++;
    if (g->pending == FUEL_PARKED || g->phase_seconds <= 30) return;
    if (!g->rest_samples) {
        g->rest_min = g->rest_max = mv;
        g->rest_sum = 0;
    }
    if (mv < g->rest_min) g->rest_min = mv;
    if (mv > g->rest_max) g->rest_max = mv;
    g->rest_sum += mv;
    if (++g->rest_samples < 15) return;
    int parked = (g->rest_sum + 7) / 15;
    bool drive = g->pending == FUEL_DRIVING;
    int delta = drive ? parked - g->before_rest : g->before_rest - parked;
    if (g->rest_max - g->rest_min <= 20 && delta >= 0 && delta <= 200) {
        uint16_t *offset = drive ? &g->profile.drive_sag_mv : &g->profile.charge_lift_mv;
        *offset = (3 * *offset + delta + 2) / 4;
    }
    g->pending = FUEL_PARKED;
}

// Called once per second. Percentages approximate a conventional 4.2 V Li-ion cell.
static inline void fuel_sample(fuel_gauge *g, int mv, bool charging, bool under_load)
{
    static const int voltage[] = {3200, 3450, 3580, 3680, 3740, 3790, 3860, 3950, 4050, 4200};
    static const int soc[] =     {   0,    5,   10,   20,   35,   50,   65,   80,   90,  100};
    if (mv < 2500 || mv > 4350) {
        *g = (fuel_gauge){.profile = g->profile};
        return;
    }
    enum fuel_phase phase = charging ? (under_load ? FUEL_MIXED : FUEL_CHARGING)
                                     : (under_load ? FUEL_DRIVING : FUEL_PARKED);
    fuel_observe(g, phase, mv);
    int corrected = mv;
    if (phase == FUEL_DRIVING && mv > 3450) {
        // Fade out compensation near empty so it cannot hide a sustained low cell voltage.
        int margin = mv - 3450;
        corrected += g->profile.drive_sag_mv * (margin < 200 ? margin : 200) / 200;
    } else if (phase == FUEL_CHARGING) {
        corrected -= g->profile.charge_lift_mv;
    }
    g->filtered_mv = g->count ? g->filtered_mv + (corrected - g->filtered_mv) /
                                 (under_load || charging ? 60.0 : 12.0) : corrected;
    if (g->count < 5) g->count++;
    int estimate = 100;
    for (unsigned i = 1; i < sizeof(voltage)/sizeof(voltage[0]); i++) {
        if (g->filtered_mv <= voltage[i]) {
            double x = (g->filtered_mv - voltage[i-1]) / (voltage[i] - voltage[i-1]);
            estimate = x < 0 ? 0 : (int)(soc[i-1] + x * (soc[i]-soc[i-1]) + 0.5);
            break;
        }
    }
    // A charger may hold the terminal at 4.2 V throughout its taper phase.
    g->percent = charging && estimate > 95 ? 95 : estimate;
    g->low = g->percent <= (g->low ? 13 : 10);
    g->critical = g->percent <= (g->critical ? 7 : 5);
}
