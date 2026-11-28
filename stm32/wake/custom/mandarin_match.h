/* Mandarin keyword screening shared by the real-time listener and PCM replay. */
#pragma once
#include "nihao_xiaozhi.h"
#include "candidate_templates.h"
#include <stdbool.h>
#include <float.h>
#include <string.h>

#include "mandarin_state.h"

static void mandarin_reset(MandarinWake *w) {
    w->filled = w->until_next = w->recent = 0;
    w->last_cnn = w->last_match = false;
}

static void mandarin_init(MandarinWake *w) {
    mandarin_reset(w);
    for (unsigned f = 0; f < 9; ++f) {
        for (unsigned difference = 0; difference < 256; ++difference) {
            float d = difference / spread[f];
            w->cost[f][difference] = d*d < 16.f ? d*d : 16.f;
        }
    }
}

static float mandarin_match(const MandarinWake *w) {
    float best = -FLT_MAX;
    for (int duration = 24; duration <= 64; duration += 4) {
        const int8_t *parts[16];
        for (int k = 0; k < 16; ++k)
            parts[k] = &w->frames[98 - duration + (2*k + 1)*duration/32][1];
        float first = FLT_MAX, second = FLT_MAX, other = FLT_MAX;
        for (unsigned t = 0; t < TEMPLATE_COUNT; ++t) {
            float sum = 0, worst = 0;
            for (int quarter = 0; quarter < 4; ++quarter) {
                float distance = 0;
                for (int k = quarter*4; k < (quarter+1)*4; ++k)
                    for (int f = 0; f < 9; ++f) {
                        int d = parts[k][f] - patterns[t][k][f];
                        distance += w->cost[f][d < 0 ? -d : d];
                    }
                distance /= 36.f;
                sum += distance;
                if (distance > worst) worst = distance;
            }
            float distance = .15f*sum + .4f*worst;
            if (t >= TARGET_COUNT) {
                if (distance < other) other = distance;
            } else if (distance < first) {
                second = first; first = distance;
            } else if (distance < second) {
                second = distance;
            }
        }
        float score = (other < 1.f ? other : 1.f) - .5f*(first + second);
        if (score > best) best = score;
    }
    return best;
}

static bool mandarin_step(MandarinWake *w, const int8_t frame[10]) {
    memmove(w->frames[0], w->frames[1], sizeof w->frames - sizeof w->frames[0]);
    memcpy(w->frames[98], frame, sizeof w->frames[0]);
    if (w->filled < 99 && ++w->filled < 99) return false;
    if (w->until_next) { --w->until_next; return false; }
    w->until_next = 3;
    bool cnn = nihao_xiaozhi_detect(w->frames);
    bool matched = mandarin_match(w) >= match_threshold;
    if (matched && w->last_match) w->recent = 5;
    bool hit = cnn && w->last_cnn && w->recent;
    if (w->recent) --w->recent;
    w->last_cnn = cnn;
    w->last_match = matched;
    return hit;
}
