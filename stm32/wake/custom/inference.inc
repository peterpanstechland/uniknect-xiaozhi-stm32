
/* 99 consecutive 10-coefficient signed MFCC frames, oldest first. */
static inline float nihao_xiaozhi_score(const int8_t frames[99][10]) {
    float score = kws_dense_bias[0];
    for (int c = 0; c < 12; ++c) {
        for (int region = 0; region < 4; ++region) {
            float sum = 0.f;
            for (int t = 0; t < 12; ++t) {
                const int start = 2 * (region * 12 + t);
                float conv = kws_conv_bias[c];
                for (int f = 0; f < 10; ++f)
                    for (int k = 0; k < 5; ++k)
                        conv += (frames[start + k][f] / 128.f) * kws_kernel[(c * 10 + f) * 5 + k];
                if (conv > 0.f) sum += conv;
            }
            score += sum * (1.f / 12.f) * kws_dense[c * 4 + region];
        }
    }
    return score;
}

static inline int nihao_xiaozhi_detect(const int8_t frames[99][10]) {
    return nihao_xiaozhi_score(frames) >= kws_threshold;
}
