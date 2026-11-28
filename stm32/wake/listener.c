#include "wake.h"
#include "mbedtls/sha256.h"
#include <stdio.h>
#include <string.h>
#ifdef VOICE_MANDARIN
#include "custom/mandarin_match.h"
#endif

#ifndef VOICE_MANDARIN
/* SHA-256 of the unchanged signed q7 arrays, in the upstream header's order. */
static const uint8_t digest[32] = {
    0xfd,0xa8,0xee,0xe7,0x15,0x17,0x60,0x9c,0xc9,0x82,0x7f,0xa9,0x9a,0x44,0xb7,0x3d,
    0x8d,0x80,0x7b,0xbc,0x42,0x13,0x77,0x1d,0xb7,0x3f,0x02,0x89,0xf0,0x9f,0x01,0x98
};
static const char *const labels[] = {"silence","unknown","yes","no","up","down","left","right","on","off","stop","go"};
#endif
static bool attempted, active;
static uint32_t read_pos, stats_at, prior_count;
static unsigned hops, votes, max_sample, nonzero, overruns, inference_ms;
/* Each decision is 300 ms apart. Two overlapping windows both classified
   a Mandarin weather question as yes at the maximum score. */
enum { YES_MIN_SCORE = 96, YES_CONFIRMATIONS = 3 };

#ifndef VOICE_MANDARIN
static bool read_weights(void) {
    WakeWeights *w = &wake_memory()->weights;
    uint8_t *dst = (uint8_t *)w, hash[32];
    int fd = file_open("UFS:kw_fda8eee7.bin", 2);
    if (fd < 0) return false;
    unsigned pos = 0;
    while (pos < sizeof *w) {
        unsigned n = sizeof *w-pos;
        if (n > 1024) n = 1024;
        if (file_read(fd,dst+pos,n) != (int)n) break;
        pos += n;
    }
    file_close(fd);
    return pos == sizeof *w && mbedtls_sha256(dst,sizeof *w,hash,0) == 0 && !memcmp(hash,digest,32);
}
#endif
__attribute__((noinline,used)) static void listen_loaded_model(void) {
    attempted = true;
    wake_model_init();
#ifdef VOICE_MANDARIN
    mandarin_init(&wake_memory()->mandarin);
#endif
    hops = votes = read_pos = prior_count = max_sample = nonzero = overruns = inference_ms = 0;
    stats_at = now_ms();
    active = inmp441_start();
    log_line(active ? "KWS ARMED / " WAKE_PROMPT : "KWS I2S CLOCK FAILED / BUTTON AVAILABLE");
}
bool wake_arm(void) {
    if (attempted) return active;
    attempted = true;
#ifndef VOICE_MANDARIN
    if (!read_weights()) { log_line("KWS MODEL MISSING OR INVALID / BUTTON AVAILABLE"); return false; }
#endif
    listen_loaded_model();
    return active;
}
void wake_disarm(void) {
    if (active) inmp441_stop();
    attempted = active = false;
}
static void reset_window(void) {
    WakeMemory *m = wake_memory();
    memset(m->window,0,sizeof m->window);
    memset(m->features,0,sizeof m->features);
#ifdef VOICE_MANDARIN
    mandarin_reset(&m->mandarin);
#endif
    hops = votes = 0;
}
__attribute__((noinline,used)) static bool feed(const int16_t *pcm, bool report) {
    wake_features(pcm);
#ifdef VOICE_MANDARIN
    WakeMemory *m = wake_memory();
    uint32_t start = now_ms();
    bool hit = mandarin_step(&m->mandarin, m->features[48]);
    if (m->mandarin.filled == 99 && m->mandarin.until_next == 3) inference_ms = now_ms()-start;
    if (hit) log_line(report ? "KWS FIXTURE / NIHAO XIAOZHI" : "KWS MIC / NIHAO XIAOZHI");
    return hit;
#else
    /* Leave CPU time for MFCC on real room audio and the MQTT control channel. */
    if (++hops < 50 || (hops-50)%15) return false;
    int score;
    uint32_t start = now_ms();
    int label = wake_classify(&score);
    inference_ms = now_ms()-start;
    bool yes = label == 2 && score >= YES_MIN_SCORE;
    votes = yes ? votes+1 : 0;
    if (report || votes >= YES_CONFIRMATIONS) {
        char line[80];
        snprintf(line,sizeof line,"KWS %s class=%s score=%d/128 infer=%u ms",
                 report ? "FIXTURE" : "MIC", labels[label],score,inference_ms);
        log_line(line);
    }
    return votes >= YES_CONFIRMATIONS;
#endif
}
/* Explicit diagnostic: only the public fixture is classified. On a hit use
   the existing cold fixture turn, which discards room audio before upload. */
static bool fixture_hit(void) {
#ifdef VOICE_MANDARIN
    /* Two seconds of 16 kHz s16le, with the same lead/tail as the Cortex replay. */
    const unsigned lead = 100, clip = 100, tail = 50;
    int fd = file_open("UFS:kw_nihao.pcm",2);
#else
    const unsigned lead = 15, clip = 50, tail = 20;
    int fd = file_open("UFS:kw_sample.pcm",2);
#endif
    if (fd < 0) { log_line("KWS TEST FILE MISSING"); return false; }
    reset_window();
    int16_t pcm[WAKE_HOP] = {0};
    bool hit = false, ok = true;
    for (unsigned i = 0; i < lead; ++i) feed(pcm,true);
    for (unsigned i = 0; i < clip; ++i) {
        if (file_read(fd,pcm,sizeof pcm) != sizeof pcm) { ok = false; break; }
        if (feed(pcm,true)) hit = true;
    }
    file_close(fd);
    memset(pcm,0,sizeof pcm);
    for (unsigned i = 0; i < tail; ++i) if (feed(pcm,true)) hit = true;
    log_line(!ok ? "KWS TEST READ FAILED" : hit ? "KWS TEST HIT" : "KWS TEST REJECT");
    reset_window();
    read_pos = inmp441_count();
    return ok && hit;
}
static void report_stats(void) {
    uint32_t now = now_ms(), frames = inmp441_count();
    unsigned elapsed = now-stats_at;
    if (!elapsed) return;
    char line[110];
    snprintf(line,sizeof line,"KWS I2S rate=%lu peak=%u nonzero=%u overruns=%u infer=%u ms",
             (unsigned long)(((uint64_t)(frames-prior_count)*1000)/elapsed),
             max_sample,nonzero,overruns,inference_ms);
    log_line(line);
    prior_count = frames; stats_at = now; max_sample = nonzero = 0;
}
static bool live_hit(void) {
    int16_t pcm[WAKE_HOP];
    uint32_t available = inmp441_count()-read_pos;
    if (available > WAKE_RING-WAKE_HALF) {
        read_pos = inmp441_count(); reset_window(); overruns++;
        return false;
    }
    while (available >= WAKE_HOP) {
        if (inmp441_count()-read_pos > WAKE_RING-WAKE_HALF) {
            read_pos = inmp441_count(); reset_window(); overruns++;
            return false;
        }
        for (unsigned i = 0; i < WAKE_HOP; ++i) {
            pcm[i] = wake_capture()->samples[(read_pos+i)%WAKE_RING];
            unsigned v = pcm[i] < 0 ? -(int)pcm[i] : pcm[i];
            if (v > max_sample) max_sample = v;
            if (v) nonzero++;
        }
        read_pos += WAKE_HOP;
        if (feed(pcm,false)) return true;
        available -= WAKE_HOP;
    }
    return false;
}
enum action wake_wait(unsigned timeout) {
    wake_arm();
    uint32_t start = now_ms();
    do {
        enum action a = next_action(4);
        if (a == WAKE_STATS) { if (active) report_stats(); a = IDLE; }
        if (a == WAKE_TEST) {
#ifdef VOICE_MANDARIN
            if (active) fixture_hit();
            a = IDLE;
#else
            a = active && fixture_hit() ? COLD_FIXTURE : IDLE;
#endif
        }
        if (a == IDLE && active && live_hit()) a = WAKE_TALK;
        if (a != IDLE) { wake_disarm(); return a; }
        if (active && now_ms()-stats_at >= 10000) report_stats();
    } while (now_ms()-start < timeout);
    return IDLE;
}
