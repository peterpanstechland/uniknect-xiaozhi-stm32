/* SRAM-only bench: the host supplies two seconds of PCM, the MCU runs both decisions. */
#include "wake.h"
#include "mandarin_match.h"
#include <string.h>

static WakeMemory memory;
WakeMemory *wake_memory(void) { return &memory; }
int16_t input_pcm[32000];
volatile uint32_t command, offset_samples, clip_hit, ready;
static MandarinWake classifier;

static unsigned check_clip(unsigned offset) {
    unsigned hit = 0;
    mandarin_init(&classifier);
    wake_model_init();
    int lead = 32000 + (int)offset;
    int hops = (lead + 32000 + 16000) / WAKE_HOP;
    for (int h = 0; h < hops; ++h) {
        int16_t pcm[WAKE_HOP];
        for (int i = 0; i < WAKE_HOP; ++i) {
            int index = h*WAKE_HOP + i - lead;
            pcm[i] = (unsigned)index < 32000 ? input_pcm[index] : 0;
        }
        wake_features(pcm);
        if (mandarin_step(&classifier, memory.features[48])) hit = 1;
    }
    return hit;
}

extern unsigned char _sbss, _ebss;
void replay_entry(void) {
    __asm volatile ("cpsid i");
    *(volatile uint32_t *)0xe000ed88 |= 0xfu << 20;
    __asm volatile ("dsb\n isb");
    memset(&_sbss, 0, (uintptr_t)&_ebss - (uintptr_t)&_sbss);
    ready = 0x4b575331;
    for (;;) {
        if (command == 1) {
            clip_hit = check_clip(offset_samples);
            command = 2;
        }
    }
}
__attribute__((section(".isr_vector"), used))
const uintptr_t replay_vector[] = {0x20050000, (uintptr_t)replay_entry};
