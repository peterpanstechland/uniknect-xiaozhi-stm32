#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    int8_t frames[99][10];
    float cost[9][256];
    unsigned filled, until_next, recent;
    bool last_cnn, last_match;
} MandarinWake;
