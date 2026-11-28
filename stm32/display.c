#include "voice.h"
#include "stm32f413xx.h"
#include <string.h>

/* Five columns per glyph, least significant bit at the top. */
#ifndef VOICE_OFFICIAL_LCD
static const uint8_t letters[][5] = {
    {126, 17, 17, 17, 126}, {127, 73, 73, 73, 54}, {62, 65, 65, 65, 34},  {127, 65, 65, 34, 28},
    {127, 73, 73, 73, 65},  {127, 9, 9, 9, 1},     {62, 65, 73, 73, 122}, {127, 8, 8, 8, 127},
    {0, 65, 127, 65, 0},    {32, 64, 65, 63, 1},   {127, 8, 20, 34, 65},  {127, 64, 64, 64, 64},
    {127, 2, 12, 2, 127},   {127, 4, 8, 16, 127},  {62, 65, 65, 65, 62},  {127, 9, 9, 9, 6},
    {62, 65, 81, 33, 94},   {127, 9, 25, 41, 70},  {70, 73, 73, 73, 49},  {1, 1, 127, 1, 1},
    {63, 64, 64, 64, 63},   {31, 32, 64, 32, 31},  {63, 64, 56, 64, 63},  {99, 20, 8, 20, 99},
    {7, 8, 112, 8, 7},      {97, 81, 73, 69, 67}};
#endif
static void spi(uint8_t v) {
    while (!(SPI1->SR & SPI_SR_TXE)) {
    }
    *(volatile uint8_t *)&SPI1->DR = v;
}
static void command(uint8_t cmd, const uint8_t *data, unsigned n) {
    GPIOD->BSRR = 1u << 30;
    GPIOF->BSRR = 1u << 28;
    spi(cmd);
    while (SPI1->SR & SPI_SR_BSY) {
    }
    GPIOF->BSRR = 1u << 12;
    while (n--)
        spi(*data++);
    while (SPI1->SR & SPI_SR_BSY) {
    }
    GPIOD->BSRR = 1u << 14;
}
static void panel_init(void) {
    GPIOA->MODER = (GPIOA->MODER & ~((3u << 10) | (3u << 14))) | (2u << 10) | (2u << 14);
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~((15u << 20) | (15u << 28))) | (5u << 20) | (5u << 28);
    GPIOD->MODER = (GPIOD->MODER & ~(3u << 28)) | (1u << 28);
    GPIOF->MODER = (GPIOF->MODER & ~(3u << 24)) | (1u << 24);
    GPIOD->BSRR = 1u << 14;
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | SPI_CR1_BR_1 | SPI_CR1_SPE;
    command(1, NULL, 0);
    pause_ms(150);
    command(0x11, NULL, 0);
    pause_ms(150);
    command(0x3a, (uint8_t[]){5}, 1);
#ifdef VOICE_WAKE
    command(0x36, (uint8_t[]){0xc0}, 1); /* MX | MY, RGB order on this 128x160 shield */
#else
    command(0x36, (uint8_t[]){0xa0}, 1);
#endif
    command(0x13, NULL, 0);
}
#ifndef VOICE_WAKE
void status(const char *s) {
    static bool init;
    log_line(s);
    if (!init) {
        panel_init();
        command(0x29, NULL, 0);
        init = true;
    }
    GPIOB->BSRR = (1u << (strcmp(s, "READY") == 0 ? 0 : 16));
    command(0x2a, (uint8_t[]){0, 1, 0, 160}, 4);
    command(0x2b, (uint8_t[]){0, 2, 0, 129}, 4);
    command(0x2c, NULL, 0);
    GPIOD->BSRR = 1u << 30;
    for (unsigned y = 0; y < 128; y++) {
        const char *line = y < 45 ? "VOICE C" : s;
        unsigned top = y < 45 ? 12 : 54;
        for (unsigned x = 0; x < 160; x++) {
            unsigned col = x / 12, bit = (y - top) / 2;
            bool set = false;
            if (y >= top && bit < 7 && col < strlen(line) && (x % 12) < 10) {
                int glyph = line[col] - 'A';
                if (glyph >= 0 && glyph < 26)
                    set = letters[glyph][(x % 12) / 2] & (1 << bit);
            }
            spi(set ? 0xff : 0);
            spi(set ? 0xff : 0);
        }
    }
    while (SPI1->SR & SPI_SR_BSY) {
    }
    GPIOD->BSRR = 1u << 14;
}

#elif defined(VOICE_OFFICIAL_LCD)
void lcd_board_start(void) {
    panel_init();
    command(0x2a,(uint8_t[]){0,0,0,131},4);
    command(0x2b,(uint8_t[]){0,0,0,161},4);
    command(0x2c,NULL,0);
    GPIOD->BSRR=1u<<30;
    for (int i=0; i<132*162; ++i) { spi(0xff); spi(0xff); }
    while (SPI1->SR & SPI_SR_BSY) {}
    GPIOD->BSRR=1u<<14;
    command(0x29,NULL,0);
}
void lcd_board_write(int x,int y,int w,int h,const uint16_t *rgb) {
    command(0x2a,(uint8_t[]){0,x+2,0,x+w+1},4);
    command(0x2b,(uint8_t[]){0,y+1,0,y+h},4);
    command(0x2c,NULL,0);
    GPIOD->BSRR=1u<<30;
    for (int i=0; i<w*h; ++i) { uint16_t v=rgb[i]; spi(v>>8); spi(v); }
    while (SPI1->SR & SPI_SR_BSY) {}
    GPIOD->BSRR=1u<<14;
}
void status(const char *state) {
    extern void official_status(const char *);
    log_line(state);
    official_status(state);
    GPIOB->BSRR=1u<<(!strcmp(state,WAKE_PROMPT) || !strcmp(state,"READY") ? 0 : 16);
}
#else
#include "screen_glyphs.h"
#include "official_emoji.h"
#include <stdio.h>

enum { W = 128, H = 160, X0 = 2, Y0 = 1 };
enum { BG = 0x0000, PAPER = 0xffff, FAINT = 0xad55, MINT = 0x76d5 };
enum scene { BOOT, IDLE_FACE, LISTEN_FACE, THINK_FACE, SPEAK_FACE, ERROR_FACE };
static enum scene scene;
static enum emoji mood;
static bool initialized;
static int volume = -1;

static void window(int x, int y, int w, int h) {
    command(0x2a, (uint8_t[]){0,x,0,x+w-1}, 4);
    command(0x2b, (uint8_t[]){0,y,0,y+h-1}, 4);
    command(0x2c, NULL, 0);
    GPIOD->BSRR = 1u << 30;
}
static void end_pixels(void) {
    while (SPI1->SR & SPI_SR_BSY) {}
    GPIOD->BSRR = 1u << 14;
}
static void pixels(uint16_t c, unsigned count) {
    while (count--) { spi(c >> 8); spi((uint8_t)c); }
}
static void box(int x, int y, int w, int h, uint16_t c) {
    if (w <= 0 || h <= 0) return;
    window(X0+x, Y0+y, w, h);
    pixels(c, w*h);
    end_pixels();
}
static void text16(int x, int y, const char *word, uint16_t color) {
    while (*word) {
        if ((unsigned char)*word < 128) {
            char ch = *word++;
            if (ch >= 'A' && ch <= 'Z') {
                window(X0+x, Y0+y+2, 10, 14);
                for (int r=0; r<14; ++r)
                    for (int c=0; c<5; ++c)
                        pixels(letters[ch-'A'][c] & (1u << (r/2)) ? color : BG, 2);
                end_pixels();
            }
            x += ch == ' ' ? 4 : 12;
        } else {
            const char *p = ui_chars;
            while (*p && memcmp(p, word, 3)) p += 3;
            if (*p) {
                const uint16_t *rows = ui_glyphs[(p-ui_chars)/3];
                window(X0+x, Y0+y, 16, 16);
                for (int r=0; r<16; ++r)
                    for (int c=15; c>=0; --c) pixels((rows[r] >> c) & 1 ? color : BG, 1);
                end_pixels();
            }
            word += 3;
            x += 16;
        }
    }
}
/* The same emotion identifiers and PNGs are used by XiaoZhi's LCD display. */
static void unpack_face(uint8_t *indices, enum emoji icon) {
    const uint8_t *src = emoji_data + emoji_offsets[icon];
    unsigned pos = 0;
    while (pos < 32 * 32) {
        uint8_t code = *src++;
        if (code < 0x80) {
            unsigned count = 1 + (code >> 5);
            memset(indices + pos, code & 31, count);
            pos += count;
        } else if (code < 0xc0) {
            pos += 1 + (code & 63); /* keep pixels from neutral */
        } else {
            unsigned count = 1 + (code & 63);
            while (count--) { indices[pos] = indices[pos - 32]; ++pos; }
        }
    }
}
static void draw_face(void) {
    enum emoji icon = mood;
    if (scene == THINK_FACE) icon = EMOJI_THINKING;
    else if (scene == ERROR_FACE) icon = EMOJI_CONFUSED;
    else if (scene != SPEAK_FACE) icon = EMOJI_NEUTRAL;
    static int shown = -1;
    if ((int)icon == shown) return;
    uint8_t indices[32 * 32];
    unpack_face(indices, EMOJI_NEUTRAL);
    if (icon != EMOJI_NEUTRAL) unpack_face(indices, icon);
    enum { SCALE = 3, SIZE = 32 * SCALE };
    window(X0 + (W - SIZE) / 2, Y0 + 32, SIZE, SIZE);
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned repeat = 0; repeat < SCALE; ++repeat)
            for (unsigned x = 0; x < 32; ++x)
                pixels(emoji_palette[indices[y * 32 + x]], SCALE);
    end_pixels();
    shown = icon;
}
void display_emotion(const char *value) {
    mood = EMOJI_NEUTRAL;
    for (int i = 0; i < EMOJI_COUNT; ++i) {
        if (!strcmp(value, emoji_names[i])) { mood = (enum emoji)i; break; }
    }
    if (initialized && scene == SPEAK_FACE) draw_face();
    char msg[48];
    snprintf(msg, sizeof msg, "XZ DISPLAY EMOTION %s", emoji_names[mood]);
    log_line(msg);
}
void display_volume(int percent) {
    volume = percent;
    if (!initialized) return;
    text16(8,137,"音量",FAINT);
    for (int i=0; i<10; ++i) {
        int h = 4+i;
        box(47+7*i,151-h,5,h, percent >= 0 && i < (percent+9)/10 ? MINT : 0x21a8);
    }
}
void status(const char *s) {
    log_line(s);
    if (!initialized) {
        panel_init();
        /* The ST7735 has 132 x 162 GRAM cells behind the 128 x 160 glass. */
        window(0,0,132,162); pixels(BG,132u*162u); end_pixels();
        command(0x29, NULL, 0);
        initialized = true;
        text16(8,6,"小智",PAPER);
        box(8,132,112,1,0x21a8);
        display_volume(volume);
        log_line("LCD ST7735 / XIAOZHI NOTO COLOR / PORTRAIT C8");
    }
    const char *label = "连接中";
    int width = 48;
    scene = BOOT;
    if (!strcmp(s,WAKE_PROMPT)) { scene=IDLE_FACE;
#ifdef VOICE_MANDARIN
        label="NI HAO XIAO ZHI"; width=120;
#else
        label="说声 YES"; width=72;
#endif
     }
    else if (!strcmp(s,"PRESS TO TALK") || !strcmp(s,"READY")) { scene=IDLE_FACE; label="按键开始"; width=64; }
    else if (!strcmp(s,"LISTENING") || !strcmp(s,"TRAINING MIC ONLY")) { scene=LISTEN_FACE; label="请说话"; }
    else if (!strcmp(s,"RECEIVING") || !strcmp(s,"SENDING")) { scene=THINK_FACE; label="思考中"; }
    else if (!strcmp(s,"SPEAKING") || !strcmp(s,"PLAYBACK")) { scene=SPEAK_FACE; label="回答中"; }
    else if (!strcmp(s,"LTE READY")) { label="网络就绪"; width=64; }
    else if (strstr(s,"FAIL") || strstr(s,"RETRY")) { scene=ERROR_FACE; label="稍后重试"; width=64; }
    if (scene == LISTEN_FACE || scene == IDLE_FACE) mood = EMOJI_NEUTRAL;
    draw_face();
    box(44,6,W-44,16,BG);
    text16(W-6-width,6,label,PAPER);
    GPIOB->BSRR = 1u << (scene == IDLE_FACE ? 0 : 16);
}
#endif
