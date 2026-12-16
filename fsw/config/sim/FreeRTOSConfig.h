/*
 * FreeRTOSConfig.h: OV-1, simulation target (FreeRTOS POSIX port, Linux/Docker).
 *
 * The STM32 target gets its own copy in config/stm32/ (Phase 13). Keep the
 * two as similar as possible so the flight code behaves the same on both.
 *
 * This is a C header (the kernel is C), so only use preprocessor constants here.
 */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/* ---- Scheduler --------------------------------------------------------- */
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 0
#define configTICK_RATE_HZ                      1000   /* 1 ms tick */
/* Priorities 0..7: DESIGN.md §4.2 uses 2..7 for our tasks, 0 is idle. */
#define configMAX_PRIORITIES                    8
#define configMAX_TASK_NAME_LEN                 16
#define configTICK_TYPE_WIDTH_IN_BITS           TICK_TYPE_WIDTH_64_BITS
#define configIDLE_SHOULD_YIELD                 1

/* Stack depth is in words (StackType_t = 8 bytes on 64-bit Linux).
 * Each FreeRTOS task is a pthread in the POSIX port, and glibc needs at least
 * PTHREAD_STACK_MIN (16 KiB) plus room for printf, so 4096 words = 32 KiB. */
#define configMINIMAL_STACK_SIZE                4096

/* ---- Memory: static only (DESIGN.md §4.6 "no heap after init") ---------- */
/* Dynamic allocation is OFF, so xTaskCreate()/xQueueCreate() don't even
 * exist; any accidental use is a compile error, not a runtime surprise. */
#define configSUPPORT_STATIC_ALLOCATION         1
#define configSUPPORT_DYNAMIC_ALLOCATION        0
/* Let the kernel own the idle task's static memory, so we don't have to
 * write vApplicationGetIdleTaskMemory() ourselves. */
#define configKERNEL_PROVIDED_STATIC_MEMORY     1

/* ---- Features ----------------------------------------------------------- */
#define configUSE_MUTEXES                       1
#define configUSE_RECURSIVE_MUTEXES             0
#define configUSE_COUNTING_SEMAPHORES           0
#define configUSE_QUEUE_SETS                    0
#define configUSE_TASK_NOTIFICATIONS            1
#define configUSE_TIMERS                        0  /* tasks use sat_time, not software timers */
#define configUSE_CO_ROUTINES                   0
#define configQUEUE_REGISTRY_SIZE               0
#define configUSE_TRACE_FACILITY                0
#define configGENERATE_RUN_TIME_STATS           0

/* ---- Hooks (none yet) --------------------------------------------------- */
#define configUSE_IDLE_HOOK                     0
#define configUSE_TICK_HOOK                     0
#define configUSE_MALLOC_FAILED_HOOK            0
/* Stack-overflow checking doesn't work reliably on the POSIX port (stacks
 * belong to pthreads). It will be turned on for STM32. */
#define configCHECK_FOR_STACK_OVERFLOW          0

/* ---- Optional API functions -------------------------------------------- */
#define INCLUDE_vTaskDelay                      1
#define INCLUDE_xTaskDelayUntil                 1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_vTaskDelete                     1  /* watchdog restarts frozen tasks */
#define INCLUDE_xTaskGetCurrentTaskHandle       1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_vTaskPrioritySet                1

/* ---- Asserts ------------------------------------------------------------ */
/* A failed kernel assert is a software bug: print where and stop hard so it
 * can't be missed in CI. (On STM32 this becomes "disable IRQs + spin" so the
 * watchdog resets the board.) */
#ifndef __ASSEMBLER__
#include <stdio.h>
#include <stdlib.h>
#define configASSERT(x)                                                    \
    do {                                                                   \
        if (!(x)) {                                                        \
            fprintf(stderr, "FreeRTOS assert failed: %s:%d\n", __FILE__,   \
                    __LINE__);                                             \
            abort();                                                       \
        }                                                                  \
    } while (0)
#endif

#endif /* FREERTOS_CONFIG_H */
