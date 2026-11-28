#pragma once
#include <stdint.h>
#define configCPU_CLOCK_HZ 96000000UL
#define configTICK_RATE_HZ 1000
#define configUSE_PREEMPTION 1
#define configMAX_PRIORITIES 4
#define configMINIMAL_STACK_SIZE 160
#ifdef VOICE_XIAOZHI
#define configTOTAL_HEAP_SIZE (40 * 1024)
#else
#define configTOTAL_HEAP_SIZE (32 * 1024)
#endif
#define configMAX_TASK_NAME_LEN 12
#define configUSE_TIMERS 0
#define configUSE_MUTEXES 0
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configUSE_16_BIT_TICKS 0
#define configPRIO_BITS 4
#define configKERNEL_INTERRUPT_PRIORITY 0xf0
#define configMAX_SYSCALL_INTERRUPT_PRIORITY 0x50
#define configCHECK_FOR_STACK_OVERFLOW 2
#define INCLUDE_vTaskDelay 1
#define vPortSVCHandler SVC_Handler
#define xPortPendSVHandler PendSV_Handler
#define xPortSysTickHandler SysTick_Handler
#define configASSERT(x)                                                                            \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            __asm volatile("cpsid i");                                                             \
            for (;;) {                                                                             \
            }                                                                                      \
        }                                                                                          \
    } while (0)
