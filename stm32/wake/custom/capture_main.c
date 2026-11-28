#include "wake.h"
#include "FreeRTOS.h"
#include "task.h"

static WakeCapture microphone;
static volatile bool active; /* Read by the ST-LINK recorder after DMA startup. */

WakeCapture *wake_capture(void) { return &microphone; }

static void record_task(void *argument) {
    (void)argument;
    active = inmp441_start();
    status(active ? "TRAINING MIC ONLY" : "MIC FAILED");
    for (;;) pause_ms(1000);
}

int main(void) {
    hw_init();
    configASSERT(xTaskCreate(record_task, "record", 1024, NULL, 1, NULL) == pdPASS);
    vTaskStartScheduler();
    for (;;) {}
}
