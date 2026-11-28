#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int temp10, rh10, light, x, y, z;
    uint32_t climate_at, motion_at, shakes, shake_at;
    bool climate_ok, motion_ok;
} BoardReadings;

void sensors_start(void);
void sensors_poll(unsigned light_adc);
BoardReadings sensors_read(void);
bool sensors_take_shake(unsigned max_age_ms);
void sensors_describe(const char *view, char *out, unsigned cap);
void gnss_start(void);
void gnss_describe(bool location, char *out, unsigned cap);
void shake_feedback(void);
void display_temperature(bool valid, int tenths);
int sensor_at_query(const char *cmd, const char *prefix, void (*row)(char *,void *), void *ctx);
