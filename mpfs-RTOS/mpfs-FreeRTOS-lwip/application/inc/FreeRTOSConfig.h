/*
 * FreeRTOS V11.3.0 - Copyright (C) 2020 Amazon.com, Inc. or its affiliates.
 * Optimized for PolarFire SoC (MPFS) + lwIP TCP/IP Stack Integration
 */

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/* PolarFire SoC HAL and MMUART driver headers */
#include "mpfs_hal/mss_hal.h"
#include "drivers/mss/mss_mmuart/mss_uart.h"

/* --------------------------------------------------------------------------
 * PolarFire SoC CLINT Timer & Kernel Scheduler Configuration
 * -------------------------------------------------------------------------- */

/* Base address of PolarFire SoC Core Local Interruptor (CLINT) */
#define CLINT_CTRL_ADDR                         ( 0x02000000UL )

/* Address of the 64-bit free-running `mtime` counter register inside CLINT */
#define configMTIME_BASE_ADDRESS                ( CLINT_CTRL_ADDR + 0xBFF8UL )

/* Base address of the `mtimecmp` compare registers used for tick generation */
#define configMTIMECMP_BASE_ADDRESS             ( CLINT_CTRL_ADDR + 0x4000UL )

/* 1 = preemptive scheduling active; 0 = cooperative scheduling only */
#define configUSE_PREEMPTION                    1

/* 1 = call `vApplicationIdleHook()` in idle task; 0 = disabled */
#define configUSE_IDLE_HOOK                     0

/* 1 = call `vApplicationTickHook()` on every RTOS tick; 0 = disabled */
#define configUSE_TICK_HOOK                     0

/* PolarFire SoC CLINT `mtime` timer clock frequency (1 MHz) */
#define configCPU_CLOCK_HZ                      ( 1000000UL )

/* Desired RTOS tick rate in Hertz (1000 Hz = 1 ms tick period) */
#define configTICK_RATE_HZ                      ( ( TickType_t ) 1000 )

/* Total number of task priority levels (0 = lowest/idle, `configMAX_PRIORITIES - 1` = highest) */
#define configMAX_PRIORITIES                    ( 7 )

/* Minimum stack size (in `StackType_t` words) for idle and small tasks */
#define configMINIMAL_STACK_SIZE                ( ( unsigned short ) 512 )

/* Total FreeRTOS heap size (in bytes) allocated statically for tasks, queues, and semaphores */
#define configTOTAL_HEAP_SIZE                   ( ( size_t ) ( 128 * 1024 ) )

/* Maximum length (including null terminator) of task name strings */
#define configMAX_TASK_NAME_LEN                 ( 16 )

/* Enable kernel trace/debug bookkeeping structures */
#define configUSE_TRACE_FACILITY                1

/* 0 = use 32-bit `TickType_t` (avoids rapid 16-bit tick rollover); 1 = 16-bit ticks */
#define configUSE_16_BIT_TICKS                  0

/* 0 = idle task does not yield to equal-priority tasks; 1 = yield */
#define configIDLE_SHOULD_YIELD                 0

/* Enable mutexes (with priority inheritance) */
#define configUSE_MUTEXES                       1

/* Maximum number of queues/semaphores registered in the kernel queue registry */
#define configQUEUE_REGISTRY_SIZE               8

/* Stack overflow detection mode (2 = check stack guard bytes + top of stack) */
#define configCHECK_FOR_STACK_OVERFLOW          2

/* Enable recursive mutexes (`xSemaphoreCreateRecursiveMutex`) */
#define configUSE_RECURSIVE_MUTEXES             1

/* Enable `vApplicationMallocFailedHook()` if `pvPortMalloc()` fails */
#define configUSE_MALLOC_FAILED_HOOK            1

/* 0 = disable per-task application tag pointer */
#define configUSE_APPLICATION_TASK_TAG          0

/* Enable counting semaphores */
#define configUSE_COUNTING_SEMAPHORES           1

/* 0 = disable runtime execution-time statistics collection */
#define configGENERATE_RUN_TIME_STATS           0

/* 1 = use hardware/CLZ-style task selection if supported by port; 0 = generic loop */
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1

/* Enable queue sets */
#define configUSE_QUEUE_SETS                    1

/* Number of direct-to-task notification slots per task */
#define configTASK_NOTIFICATION_ARRAY_ENTRIES   3

/* --------------------------------------------------------------------------
 * Co-Routine & FreeRTOS Software Timer Settings
 * -------------------------------------------------------------------------- */

/* Co-routines are legacy and disabled */
#define configUSE_CO_ROUTINES                   0
#define configMAX_CO_ROUTINE_PRIORITIES         ( 2 )

/* Enable FreeRTOS software timers (used by lwIP timers/DHCP/ARP timeouts) */
#define configUSE_TIMERS                        1
#define configTIMER_TASK_PRIORITY               ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                16
#define configTIMER_TASK_STACK_DEPTH            ( 512 )

/* Default priority macro used by UART/application code */
#ifndef uartPRIMARY_PRIORITY
    #define uartPRIMARY_PRIORITY                ( configMAX_PRIORITIES - 3 )
#endif

/* --------------------------------------------------------------------------
 * Optional FreeRTOS API Function Inclusion Toggles
 * -------------------------------------------------------------------------- */

#define INCLUDE_vTaskPrioritySet                1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_vTaskDelete                     1
#define INCLUDE_vTaskCleanUpResources           1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_vTaskDelayUntil                 1
#define INCLUDE_vTaskDelay                      1
#define INCLUDE_eTaskGetState                   1
#define INCLUDE_xTimerPendFunctionCall          1
#define INCLUDE_xTaskAbortDelay                 1
#define INCLUDE_xTaskGetHandle                  1
#define INCLUDE_xSemaphoreGetMutexHolder        1

/* --------------------------------------------------------------------------
 * Assertions, Diagnostics, Interrupt Hook & Regression Test Flags
 * -------------------------------------------------------------------------- */

/* Assertion hook prototype and macro (`vAssertCalled()` defined in `u54_1.c`) */
void vAssertCalled( void );
#define configASSERT( x ) if( ( x ) == 0 ) vAssertCalled()

/* Direct UART output macro used by FreeRTOS RISC-V port diagnostics */
#define configPRINT_STRING( pcString )          MSS_UART_polled_tx_string( &( g_mss_uart0_lo ), pcString )

/* Disable built-in FreeRTOS port demo/regression test suites */
#define configSTART_TASK_NOTIFY_TESTS             0
#define configSTART_TASK_NOTIFY_ARRAY_TESTS       0
#define configSTART_BLOCKING_QUEUE_TESTS          0
#define configSTART_SEMAPHORE_TESTS               0
#define configSTART_POLLED_QUEUE_TESTS            0
#define configSTART_INTEGER_MATH_TESTS            0
#define configSTART_GENERIC_QUEUE_TESTS           0
#define configSTART_PEEK_QUEUE_TESTS              0
#define configSTART_MATH_TESTS                    0
#define configSTART_RECURSIVE_MUTEX_TESTS         0
#define configSTART_COUNTING_SEMAPHORE_TESTS      0
#define configSTART_QUEUE_SET_TESTS               0
#define configSTART_QUEUE_OVERWRITE_TESTS         0
#define configSTART_EVENT_GROUP_TESTS             0
#define configSTART_INTERRUPT_SEMAPHORE_TESTS     0
#define configSTART_QUEUE_SET_POLLING_TESTS       0
#define configSTART_BLOCK_TIME_TESTS              0
#define configSTART_ABORT_DELAY_TESTS             0
#define configSTART_MESSAGE_BUFFER_TESTS          0
#define configSTART_STREAM_BUFFER_TESTS           0
#define configSTART_STREAM_BUFFER_INTERRUPT_TESTS 0
#define configSTART_TIMER_TESTS                   0
#define configSTART_REGISTER_TESTS                0
#define configSTART_DELETE_SELF_TESTS             0

/* Route external machine interrupts from FreeRTOS assembly port to PLIC handler */
#define portasmHANDLE_INTERRUPT handle_m_ext_interrupt

/* Enable `uxTaskGetStackHighWaterMark()` to inspect remaining task stack headroom */
#define INCLUDE_uxTaskGetStackHighWaterMark    1

#endif /* FREERTOS_CONFIG_H */
