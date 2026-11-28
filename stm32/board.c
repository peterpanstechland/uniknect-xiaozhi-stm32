#include "voice.h"
#ifdef VOICE_OFFICIAL_LCD
#include "oracle.h"
#endif
#include "stm32f413xx.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include <string.h>
#ifdef VOICE_SENSORS
#include "sensors/sensors.h"
#endif

static uint8_t rx_ring[8192];
static unsigned rx_head;
static volatile uint8_t console_ring[64], console_read, console_write;
static QueueHandle_t keys;
extern const uint32_t g_pfnVectors[];
uint32_t SystemCoreClock = 96000000;
void _init(void) {}

void SystemInit(void) {
    SCB->VTOR = (uint32_t)g_pfnVectors;
    SCB->CPACR |= 0xf << 20;
    RCC->CR |= RCC_CR_HSION;
    while (!(RCC->CR & RCC_CR_HSIRDY)) {
    }
    RCC->CFGR = 0;
    while (RCC->CFGR & RCC_CFGR_SWS) {
    }
    RCC->CR &= ~RCC_CR_PLLON;
    while (RCC->CR & RCC_CR_PLLRDY) {
    }
    RCC->APB1ENR |= RCC_APB1ENR_PWREN;
    PWR->CR |= PWR_CR_VOS;
    FLASH->ACR = FLASH_ACR_ICEN | FLASH_ACR_DCEN | FLASH_ACR_LATENCY_3WS;
    RCC->PLLCFGR = 16 | (192 << 6) | (4 << 24); /* HSI, 96 MHz core, 48 MHz RNG */
#ifdef VOICE_XIAOZHI
    /* The Nucleo's ST-LINK supplies an 8 MHz MCO on the default solder bridges. */
    RCC->CR |= RCC_CR_HSEBYP | RCC_CR_HSEON;
    for (unsigned wait = 0; wait < 60000 && !(RCC->CR & RCC_CR_HSERDY); wait++) {}
    if (RCC->CR & RCC_CR_HSERDY)
        RCC->PLLCFGR = RCC_PLLCFGR_PLLSRC_HSE | 8 | (192 << 6) | (4 << 24);
    else
        RCC->CR &= ~(RCC_CR_HSEON | RCC_CR_HSEBYP);
#endif
    RCC->CR |= RCC_CR_PLLON;
    while (!(RCC->CR & RCC_CR_PLLRDY)) {
    }
    RCC->CFGR = RCC_CFGR_PPRE1_DIV4 | RCC_CFGR_PPRE2_DIV2 | RCC_CFGR_SW_PLL;
    while ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_PLL) {
    }
}
static void mode(GPIO_TypeDef *g, unsigned pin, unsigned m) {
    g->MODER = (g->MODER & ~(3u << (2 * pin))) | (m << (2 * pin));
}
static void alternate(GPIO_TypeDef *g, unsigned pin, unsigned af) {
    unsigned shift = (pin % 8) * 4;
    g->AFR[pin / 8] = (g->AFR[pin / 8] & ~(15u << shift)) | (af << shift);
    mode(g, pin, 2);
}
void hw_init(void) {
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN | RCC_AHB1ENR_GPIOCEN |
                    RCC_AHB1ENR_GPIODEN | RCC_AHB1ENR_GPIOFEN | RCC_AHB1ENR_GPIOGEN |
                    RCC_AHB1ENR_DMA2EN;
    RCC->AHB2ENR |= RCC_AHB2ENR_RNGEN;
    RCC->APB2ENR |= RCC_APB2ENR_USART6EN | RCC_APB2ENR_ADC1EN | RCC_APB2ENR_SPI1EN;
    RCC->APB1ENR |= RCC_APB1ENR_USART3EN;
    (void)RCC->APB1ENR;
    alternate(GPIOD, 8, 7);
    alternate(GPIOD, 9, 7);
    alternate(GPIOG, 14, 8);
    alternate(GPIOG, 9, 8);
    USART3->BRR = (24000000 + 57600) / 115200;
    USART3->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE;
    NVIC_SetPriority(USART3_IRQn, 8);
    NVIC_EnableIRQ(USART3_IRQn);
    USART6->BRR = (48000000 + 57600) / 115200;
    DMA2_Stream1->CR = 0;
    while (DMA2_Stream1->CR & DMA_SxCR_EN) {
    }
    DMA2->LIFCR = 0x0f40;
    DMA2_Stream1->PAR = (uint32_t)&USART6->DR;
    DMA2_Stream1->M0AR = (uint32_t)rx_ring;
    DMA2_Stream1->NDTR = sizeof rx_ring;
    DMA2_Stream1->CR = (5u << 25) | DMA_SxCR_MINC | DMA_SxCR_CIRC | DMA_SxCR_EN;
    USART6->CR3 = USART_CR3_DMAR;
    USART6->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE;
    mode(GPIOC, 1, 3);
    ADC1->SQR3 = 11;
    ADC1->SMPR1 = 7u << 3;
#ifdef VOICE_SENSORS
    mode(GPIOC, 5, 3);
    ADC1->SMPR1 |= 7u << 15;
#endif
    ADC1->CR2 = ADC_CR2_ADON;
    RNG->CR = RNG_CR_RNGEN;
    mode(GPIOB, 0, 1);
    mode(GPIOB, 7, 1);
    mode(GPIOB, 14, 1);
}
int modem_byte(void) {
    if (rx_head == ((sizeof rx_ring - DMA2_Stream1->NDTR) % sizeof rx_ring))
        return -1;
    int value = rx_ring[rx_head];
    rx_head = (rx_head + 1) % sizeof rx_ring;
    return value;
}
bool modem_available(void) {
    return rx_head != (sizeof rx_ring - DMA2_Stream1->NDTR) % sizeof rx_ring;
}
#ifdef VOICE_XIAOZHI
/* USART6 TX uses DMA2 stream 6 channel 5. RX remains on stream 1. */
bool modem_has_reference_clock(void) { return (RCC->PLLCFGR & RCC_PLLCFGR_PLLSRC_HSE) != 0; }
void modem_tx_begin(const void *data, unsigned n) {
    DMA2_Stream6->CR = 0;
    while (DMA2_Stream6->CR & DMA_SxCR_EN) {}
    DMA2->HIFCR = DMA_HIFCR_CTCIF6 | DMA_HIFCR_CHTIF6 | DMA_HIFCR_CTEIF6 |
                   DMA_HIFCR_CDMEIF6 | DMA_HIFCR_CFEIF6;
    DMA2_Stream6->PAR = (uint32_t)&USART6->DR;
    DMA2_Stream6->M0AR = (uint32_t)data;
    DMA2_Stream6->NDTR = n;
    USART6->CR3 |= USART_CR3_DMAT;
    DMA2_Stream6->CR = (5u << 25) | DMA_SxCR_MINC | DMA_SxCR_DIR_0 | DMA_SxCR_EN;
}
bool modem_tx_finish(void) {
    uint32_t start = now_ms();
    const unsigned errors = DMA_HISR_TEIF6 | DMA_HISR_DMEIF6;
    while (!(DMA2->HISR & (DMA_HISR_TCIF6 | errors)) && now_ms() - start < 2000)
        pause_ms(1);
    bool ok = (DMA2->HISR & (DMA_HISR_TCIF6 | errors)) == DMA_HISR_TCIF6;
    USART6->CR3 &= ~USART_CR3_DMAT;
    DMA2_Stream6->CR &= ~DMA_SxCR_EN;
    return ok;
}
void modem_uart_rate(unsigned rate) {
    while (!(USART6->SR & USART_SR_TC)) {}
    USART6->CR1 &= ~USART_CR1_UE;
    USART6->CR3 &= ~USART_CR3_DMAR;
    (void)USART6->SR;
    (void)USART6->DR;
    /* USART6 uses PCLK2, 48 MHz, oversampling by 16. */
    GPIOG->OSPEEDR |= 3u << (14 * 2);
    USART6->BRR = (48000000u + rate / 2u) / rate;
    rx_head = (sizeof rx_ring - DMA2_Stream1->NDTR) % sizeof rx_ring;
    USART6->CR3 |= USART_CR3_DMAR;
    USART6->CR1 |= USART_CR1_UE;
}
#endif
void modem_write(const void *data, size_t n) {
    const uint8_t *p = data;
    while (n--) {
        while (!(USART6->SR & USART_SR_TXE)) {
        }
        USART6->DR = *p++;
    }
}
void USART3_IRQHandler(void) {
    if (USART3->SR & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t c = USART3->DR, next = (console_write + 1) % sizeof console_ring;
        if (next != console_read) {
            console_ring[console_write] = c;
            console_write = next;
        }
    }
}
void log_line(const char *s) {
    while (*s) {
        while (!(USART3->SR & USART_SR_TXE)) {
        }
        USART3->DR = *s++;
    }
    while (!(USART3->SR & USART_SR_TXE)) {
    }
    USART3->DR = '\r';
    while (!(USART3->SR & USART_SR_TXE)) {
    }
    USART3->DR = '\n';
}
uint32_t random_word(void) {
    while (!(RNG->SR & RNG_SR_DRDY)) {
        if (RNG->SR & (RNG_SR_SECS | RNG_SR_CECS)) {
            RNG->CR = 0;
            RNG->SR = 0;
            RNG->CR = RNG_CR_RNGEN;
        }
    }
    return RNG->DR;
}
uint32_t now_ms(void) { return xTaskGetTickCount(); }
void pause_ms(unsigned ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }

#ifdef VOICE_WAKE
static int volume_steps;
static void step_volume(int delta) {
    taskENTER_CRITICAL();
    if (volume_steps + delta >= -16 && volume_steps + delta <= 16)
        volume_steps += delta;
    taskEXIT_CRITICAL();
}
int take_volume_steps(void) {
    taskENTER_CRITICAL();
    int steps = volume_steps;
    volume_steps = 0;
    taskEXIT_CRITICAL();
    return steps;
}
/* With the antennas on top and joystick below the LCD, the measured PC1
   codes for up, right, down, left, center were 90, 3405, 2062, 744, 1315. */
enum nav_key { NAV_OPEN, NAV_CENTER, NAV_UP, NAV_DOWN, NAV_LEFT, NAV_RIGHT, NAV_OTHER };
static __attribute__((noinline)) enum nav_key nav_key(unsigned adc) {
    if (adc > 3720) return NAV_OPEN;
    if (adc >= 2900 && adc <= 3620) return NAV_RIGHT;
    if (adc >= 450 && adc <= 1000) return NAV_LEFT;
    if (adc >= 1060 && adc <= 1600) return NAV_CENTER;
    if (adc < 220) return NAV_UP;
    if (adc >= 1750 && adc <= 2370) return NAV_DOWN;
    return NAV_OTHER;
}
#endif
static void inputs(void *unused) {
    (void)unused;
    unsigned stable = 0;
#ifdef VOICE_WAKE
    enum nav_key candidate = NAV_OPEN, held = NAV_OPEN;
#else
    bool held = false;
#endif
    char cmd[16];
    unsigned len = 0;
#ifdef VOICE_SENSORS
    sensors_start();
    uint32_t sampled=0;
#endif
    for (;;) {
        enum action action = IDLE;
        ADC1->CR2 |= ADC_CR2_SWSTART;
        while (!(ADC1->SR & ADC_SR_EOC)) {
        }
#ifdef VOICE_WAKE
        enum nav_key key = nav_key(ADC1->DR);
#ifdef VOICE_SENSORS
        if (now_ms()-sampled>=20) {
            sampled=now_ms();
            ADC1->SQR3=15;
            ADC1->CR2 |= ADC_CR2_SWSTART;
            while (!(ADC1->SR & ADC_SR_EOC)) {}
            unsigned light=ADC1->DR;
            ADC1->SQR3=11;
            sensors_poll(light);
        }
#endif
        if (key != candidate) { candidate = key; stable = 0; }
        if (stable < 5 && ++stable == 5) {
            if (held == NAV_OPEN) {
                if (key == NAV_CENTER) action = BUTTON_TALK;
#ifdef VOICE_OFFICIAL_LCD
                if (key == NAV_RIGHT) action=NAV_FORWARD;
                if (key == NAV_LEFT) action=NAV_BACK;
                if (oracle_page_now()!=APP_CLOSED && oracle_page_now()!=APP_READING) {
                    if (key == NAV_UP) action=NAV_PREV;
                    if (key == NAV_DOWN) action=NAV_NEXT;
                } else
#endif
                {
                    if (key == NAV_UP) step_volume(1);
                    if (key == NAV_DOWN) step_volume(-1);
                }
            }
            held = key;
        }
#else
        bool pressed = ADC1->DR < 3700;
        stable = pressed == held ? 0 : stable + 1;
        if (stable >= 3) {
            held = pressed;
            stable = 0;
            if (held)
                action = BUTTON_TALK;
        }
#endif
        while (console_read != console_write) {
            char c = console_ring[console_read];
            console_read = (console_read + 1) % sizeof console_ring;
            if (c == '\r' || c == '\n') {
                cmd[len] = 0;
#ifdef VOICE_OFFICIAL_LCD
                if (!strcmp(cmd,"RIGHT")) action=NAV_FORWARD;
                if (!strcmp(cmd,"LEFT")) action=NAV_BACK;
                if (!strcmp(cmd,"UP")) action=NAV_PREV;
                if (!strcmp(cmd,"DOWN")) action=NAV_NEXT;
                if (!strcmp(cmd,"OK")) action=BUTTON_TALK;
#endif
                if (!strcmp(cmd, "TEST"))
                    action = FIXTURE;
#ifdef VOICE_WAKE
                if (!strcmp(cmd, "VOL+")) step_volume(1);
                if (!strcmp(cmd, "VOL-")) step_volume(-1);
                if (!strcmp(cmd, "KWSTEST")) action = WAKE_TEST;
                if (!strcmp(cmd, "KWSSTAT")) action = WAKE_STATS;
#endif
#ifdef VOICE_XIAOZHI
                if (!strcmp(cmd, "TEST6"))
                    action = LONG_FIXTURE;
                if (!strcmp(cmd, "TESTREPLY"))
                    action = LONG_REPLY;
                if (!strcmp(cmd, "TESTCOLD"))
                    action = COLD_FIXTURE;
#ifdef VOICE_XZ_MQTT
                if (!strcmp(cmd, "END"))
                    action = END_SESSION;
#endif
#endif
                if (!strcmp(cmd, "MIC"))
                    action = MIC_TEST;
                if (!strcmp(cmd, "TALK"))
                    action = TALK;
                len = 0;
            } else if (len < sizeof(cmd) - 1)
                cmd[len++] = c;
        }
        if (action != IDLE)
            xQueueSend(keys, &action, 0);
        pause_ms(2);
    }
}
void ui_start(void) {
    keys = xQueueCreate(4, sizeof(enum action));
    configASSERT(keys);
    configASSERT(xTaskCreate(inputs, "buttons", 384, NULL, 2, NULL) == pdPASS);
}
enum action next_action(unsigned timeout_ms) {
    enum action action = IDLE;
    xQueueReceive(keys, &action, pdMS_TO_TICKS(timeout_ms));
    return action;
}
void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task;
    log_line(name);
    configASSERT(0);
}
