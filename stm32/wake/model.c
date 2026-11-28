/* MFCC and quantization follow Arm ML-KWS-for-MCU, Apache-2.0 (see ARM-LICENSE). */
#include "wake.h"
#include "arm_nnfunctions.h"
#include <float.h>
#include <math.h>
#include <string.h>

static const float pi = 3.14159265358979323846f;
_Static_assert(sizeof(WakeWeights) == 22604, "Packed Arm DS-CNN-S parameters");

/* Keep this entry available to the Cortex-M ELF regression runner. */
__attribute__((noinline,used)) void wake_model_init(void) {
    WakeMemory *m = wake_memory();
    for (int i = 0; i <= 320; ++i) m->hann[i] = .5f - .5f*cosf(2*pi*i/640);
    for (int k = 0; k < 10; ++k)
        for (int j = 0; j < 40; ++j)
            m->dct[k][j] = sqrtf(2.f/40)*cosf(pi/40*(j+.5f)*k);
    float low = log1pf(20.f/700), high = log1pf(4000.f/700);
    for (int bin = 0; bin <= 256; ++bin) {
        float pos = (log1pf(bin*(16000.f/1024)/700)-low)*41/(high-low)-1;
        int left = (int)floorf(pos);
        m->mel_index[bin] = left;
        m->mel_fraction[bin] = pos-left;
    }
    memset(m->window, 0, sizeof m->window);
    memset(m->features, 0, sizeof m->features);
}

/* Radix-2 FFT, bit-reversed real input. No heap or large twiddle tables. */
static void spectrum(WakeMemory *m) {
    float (*x)[2] = m->work.fft;
    unsigned rev = 0;
    for (unsigned i = 0; i < 1024; ++i) {
        x[rev][0] = i < 640 ? m->window[i] * (1.f/32768) * m->hann[i <= 320 ? i : 640-i] : 0;
        x[rev][1] = 0;
        unsigned bit = 512;
        while (bit && (rev & bit)) { rev ^= bit; bit >>= 1; }
        rev ^= bit;
    }
    for (unsigned len = 2; len <= 1024; len *= 2) {
        float step_re = cosf(-2*pi/len), step_im = sinf(-2*pi/len);
        for (unsigned base = 0; base < 1024; base += len) {
            float wr = 1, wi = 0;
            for (unsigned j = base; j < base+len/2; ++j) {
                float *a = x[j], *b = x[j+len/2];
                float re = b[0]*wr - b[1]*wi, im = b[0]*wi + b[1]*wr;
                b[0] = a[0]-re; b[1] = a[1]-im;
                a[0] += re; a[1] += im;
                float next = wr*step_re-wi*step_im;
                wi = wi*step_re+wr*step_im; wr = next;
            }
        }
    }
}
void wake_features(const int16_t *hop) {
    WakeMemory *m = wake_memory();
    memmove(m->window, m->window+WAKE_HOP, WAKE_HOP*sizeof(int16_t));
    memcpy(m->window+WAKE_HOP, hop, WAKE_HOP*sizeof(int16_t));
    spectrum(m);
    float mel[40] = {0};
    for (int bin = 0; bin <= 256; ++bin) {
        float *x = m->work.fft[bin];
        float mag = sqrtf(x[0]*x[0]+x[1]*x[1]);
        int k = m->mel_index[bin];
        float f = m->mel_fraction[bin];
        if (k >= 0 && k < 40) mel[k] += mag*(1-f);
        if (k >= -1 && k < 39) mel[k+1] += mag*f;
    }
    for (int j = 0; j < 40; ++j) mel[j] = logf(mel[j] > 0 ? mel[j] : FLT_MIN);
    memmove(m->features[0], m->features[1], 48*10);
    for (int k = 0; k < 10; ++k) {
        float sum = 0;
        for (int j = 0; j < 40; ++j) sum += m->dct[k][j]*mel[j];
        int q = (int)roundf(2*sum);
        m->features[48][k] = q < -128 ? -128 : q > 127 ? 127 : q;
    }
}

#if defined(VOICE_OFFICIAL_LCD) && !defined(VOICE_MANDARIN)
/* The English DS-CNN runs from the resource slot to leave the interrupt stack in SRAM. */
__attribute__((noinline,section(".text.lcd_english_classifier")))
#endif
int wake_classify(int *score) {
    WakeMemory *m = wake_memory();
    const WakeWeights *w = &m->weights;
    int8_t *a = m->work.nn.a, *b = m->work.nn.b;
    int16_t *col = m->work.nn.col;
    const uint8_t shifts[4][4] = {{2,5,4,8},{2,4,5,8},{3,5,5,7},{3,5,5,8}};
    arm_convolve_HWC_q7_basic_nonsquare(m->features[0],10,49,1,w->conv,64,4,10,1,4,2,2,
                                        w->bias,2,6,a,5,25,col,NULL);
    arm_relu_q7(a,8000);
    for (int i = 0; i < 4; i++) {
        const WakeLayer *l = &w->layer[i];
        const uint8_t *s = shifts[i];
        arm_depthwise_separable_conv_HWC_q7_nonsquare(a,5,25,64,l->dw,64,3,3,1,1,1,1,
                                                      l->db,s[0],s[1],b,5,25,col,NULL);
        arm_relu_q7(b,8000);
        arm_convolve_1x1_HWC_q7_fast_nonsquare(b,5,25,64,l->pw,64,1,1,0,0,1,1,
                                               l->pb,s[2],s[3],a,5,25,col,NULL);
        arm_relu_q7(a,8000);
    }
    for (unsigned c = 0; c < 64; ++c) {
        unsigned sum = 0;
        for (unsigned p = 0; p < 125; ++p) sum += a[p*64+c];
        b[c] = (int8_t)(sum*4/125);
    }
    int8_t logits[12];
    arm_fully_connected_q7(b,w->fc,64,12,2,7,w->fc_bias,logits,col);
    int best = 0;
    for (int i = 1; i < 12; i++) if (logits[i] > logits[best]) best = i;
    /* Base-2 softmax as in the reference KWS. Keep differences wide:
       saturated q7 logits can be 255 units apart. Only the winner is needed. */
    unsigned mass = 0;
    for (int i = 0; i < 12; i++) {
        unsigned delta = logits[best] - logits[i];
        if (delta <= 15) mass += 32768u >> delta;
    }
    *score = (127u*32768u + mass/2)/mass;
    return best;
}
