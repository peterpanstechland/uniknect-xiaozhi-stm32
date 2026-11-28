#include "wake.h"
#include "stm32f413xx.h"
#include <stdio.h>

static volatile uint32_t produced;
static WakeCapture *capture;
#define DMA_FLAGS (DMA_LIFCR_CFEIF3 | DMA_LIFCR_CDMEIF3 | DMA_LIFCR_CTEIF3 | DMA_LIFCR_CHTIF3 | DMA_LIFCR_CTCIF3)

bool inmp441_start(void) {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_DMA1EN;
    RCC->APB1ENR |= RCC_APB1ENR_SPI2EN;
    (void)RCC->APB1ENR;
    /* PLL input 1 MHz on HSI and HSE paths. 256 MHz / 5 / 50 / 64 = 16 kHz. */
    if (!(RCC->CR & RCC_CR_PLLI2SRDY)) {
        RCC->PLLI2SCFGR = (RCC->PLLCFGR & RCC_PLLCFGR_PLLM) | (256u<<6) | (4u<<24) | (5u<<28);
        RCC->CR |= RCC_CR_PLLI2SON;
        uint32_t start = now_ms();
        while (!(RCC->CR & RCC_CR_PLLI2SRDY))
            if (now_ms()-start >= 100) return false;
    }
    RCC->DCKCFGR &= ~RCC_DCKCFGR_I2S1SRC;
    const unsigned pins[] = {12,13,15};
    for (unsigned i = 0; i < 3; ++i) {
        unsigned pin = pins[i], shift = (pin-8)*4;
        GPIOB->AFR[1] = (GPIOB->AFR[1] & ~(15u<<shift)) | (5u<<shift);
        GPIOB->MODER = (GPIOB->MODER & ~(3u<<(pin*2))) | (2u<<(pin*2));
        GPIOB->OSPEEDR |= 3u<<(pin*2);
    }
    /* SD is tri-stated in the unselected slot or with an unplugged mic. */
    GPIOB->PUPDR = (GPIOB->PUPDR & ~(3u<<30)) | (2u<<30);
    capture = wake_capture();
    produced = 0;
    RCC->APB1RSTR |= RCC_APB1RSTR_SPI2RST;
    RCC->APB1RSTR &= ~RCC_APB1RSTR_SPI2RST;
    SPI2->I2SPR = 25;
    SPI2->I2SCFGR = SPI_I2SCFGR_I2SMOD | SPI_I2SCFGR_I2SCFG | SPI_I2SCFGR_DATLEN_0 | SPI_I2SCFGR_CHLEN;
    DMA1_Stream3->CR = 0;
    while (DMA1_Stream3->CR & DMA_SxCR_EN) {}
    DMA1->LIFCR = DMA_FLAGS;
    DMA1_Stream3->PAR = (uint32_t)&SPI2->DR;
    DMA1_Stream3->M0AR = (uint32_t)capture->dma;
    DMA1_Stream3->NDTR = sizeof capture->dma / sizeof(uint16_t);
    DMA1_Stream3->FCR = 0;
    NVIC_ClearPendingIRQ(DMA1_Stream3_IRQn);
    NVIC_SetPriority(DMA1_Stream3_IRQn, 7);
    NVIC_EnableIRQ(DMA1_Stream3_IRQn);
    DMA1_Stream3->CR = DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC | DMA_SxCR_CIRC |
                       DMA_SxCR_PL_1 | DMA_SxCR_HTIE | DMA_SxCR_TCIE | DMA_SxCR_EN;
    SPI2->CR2 = SPI_CR2_RXDMAEN;
    SPI2->I2SCFGR |= SPI_I2SCFGR_I2SE;
    return true;
}
void inmp441_stop(void) {
    NVIC_DisableIRQ(DMA1_Stream3_IRQn);
    SPI2->I2SCFGR &= ~SPI_I2SCFGR_I2SE;
    SPI2->CR2 = 0;
    DMA1_Stream3->CR &= ~DMA_SxCR_EN;
    while (DMA1_Stream3->CR & DMA_SxCR_EN) {}
    DMA1->LIFCR = DMA_FLAGS;
    NVIC_ClearPendingIRQ(DMA1_Stream3_IRQn);
}
static void collect(unsigned half) {
    uint32_t at = produced;
    for (unsigned i = 0; i < WAKE_HALF; ++i) {
        const uint16_t *slot = capture->dma[half][i];
        int32_t left = (int32_t)(((uint32_t)slot[0]<<16) | slot[1]);
        capture->samples[(at+i) % WAKE_RING] = __SSAT(left >> 13, 16);
    }
    __DMB();
    produced = at + WAKE_HALF;
}
void DMA1_Stream3_IRQHandler(void) {
    uint32_t flags = DMA1->LISR;
    DMA1->LIFCR = flags & DMA_FLAGS;
    if (flags & DMA_LISR_HTIF3) collect(0);
    if (flags & DMA_LISR_TCIF3) collect(1);
}
uint32_t inmp441_count(void) { return produced; }

/* This check also runs when LTE is down and the model file is unavailable. */
void inmp441_check_input(void) {
    if (!inmp441_start()) {
        log_line("KWS INPUT CHECK / I2S CLOCK FAILED");
        return;
    }
    pause_ms(650);  /* Allow the mic's 2^18 startup clocks before the sample window. */
    inmp441_stop();
    uint32_t frames = produced;
    if (frames < WAKE_RING) {
        log_line("KWS INPUT CHECK / INSUFFICIENT I2S FRAMES");
        return;
    }
    int lo = INT16_MAX, hi = INT16_MIN;
    unsigned nonzero = 0;
    for (unsigned i = 0; i < WAKE_RING; ++i) {
        int s = capture->samples[i];
        if (s < lo) lo = s;
        if (s > hi) hi = s;
        if (s != 0) ++nonzero;
    }
    char line[96];
    snprintf(line, sizeof line, "KWS INPUT CHECK left_min=%d left_max=%d nonzero=%u/%u", lo, hi,
             nonzero, (unsigned)WAKE_RING);
    log_line(line);
}
