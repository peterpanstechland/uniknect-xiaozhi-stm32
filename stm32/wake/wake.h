#pragma once
#include "voice.h"
#ifdef VOICE_MANDARIN
#include "custom/mandarin_state.h"
#endif

#define WAKE_HOP 320
#define WAKE_RING 4096
#define WAKE_HALF 128

typedef struct {
    int8_t dw[9*64], db[64], pw[64*64], pb[64];
} WakeLayer;
typedef struct {
    int8_t conv[40*64], bias[64];
    WakeLayer layer[4];
    int8_t fc[12*64], fc_bias[12];
} WakeWeights;
typedef struct {
    union {
        WakeWeights weights;
#ifdef VOICE_MANDARIN
        MandarinWake mandarin;
#endif
    };
    int8_t features[49][10];
    int16_t window[2*WAKE_HOP];
    float hann[321], dct[10][40], mel_fraction[257];
    int8_t mel_index[257];
    union {
        float fft[1024][2];
        struct { int8_t a[8000], b[8000]; int16_t col[1152]; } nn;
    } work;
} WakeMemory;
typedef struct {
    uint16_t dma[2][WAKE_HALF][4];
    int16_t samples[WAKE_RING];
} WakeCapture;
WakeMemory *wake_memory(void);
WakeCapture *wake_capture(void);
bool inmp441_start(void);
void inmp441_stop(void);
void inmp441_check_input(void);
uint32_t inmp441_count(void);
void wake_model_init(void);
int wake_classify(int *score);
void wake_features(const int16_t *hop);
bool wake_arm(void);
void wake_disarm(void);
enum action wake_wait(unsigned timeout);
