/**
 * @file rtos_init.c
 * @brief FreeRTOS multi-task demo with UART CLI, statistics printing, queue,
 *        mutex, software timer, and hooks for PolarFire SoC (RV64GC).
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "rtos_init.h"
#include "board_config.h"
#include "queue.h"
#include "semphr.h"
#include "timers.h"

/* Fallback no-op macro if a board does not define APP_LED_TOGGLE() */
#ifndef APP_LED_TOGGLE
#define APP_LED_TOGGLE() do { } while (0)
#endif

/* CLI line buffer sizing */
#define CLI_LINE_MAX_LEN            96U
#define CLI_POLL_DELAY_MS           20U

/* Telemetry period bounds (milliseconds) */
#define TELEM_PERIOD_MIN_MS         200U
#define TELEM_PERIOD_MAX_MS         10000U
#define TELEM_PERIOD_DEFAULT_MS     2000U

/* FreeRTOS RISC-V assembly trap handler defined in portASM.S */
extern void freertos_risc_v_trap_handler(void);

/* Event types sent over the demo queue */
typedef enum {
    DEMO_EVT_HEARTBEAT = 0U,
    DEMO_EVT_TELEMETRY_SAMPLE,
    DEMO_EVT_TIMER_TICK
} demo_event_type_t;

/* Message payload passed by value through the FreeRTOS queue */
typedef struct {
    demo_event_type_t type;
    uint32_t seq;
    TickType_t tick;
    int32_t simulated_millivolts;
    uint8_t on_demand;
} demo_event_t;

/* RTOS synchronization, IPC, timer, and task handles */
static QueueHandle_t s_event_queue = NULL;
static SemaphoreHandle_t s_uart_mutex = NULL;
static TimerHandle_t s_status_timer = NULL;

static TaskHandle_t s_heartbeat_handle = NULL;
static TaskHandle_t s_telem_handle = NULL;
static TaskHandle_t s_logger_handle = NULL;
static TaskHandle_t s_cli_handle = NULL;

/* Runtime tunable parameter protected/read across tasks */
static volatile uint32_t s_telem_period_ms = TELEM_PERIOD_DEFAULT_MS;
static volatile uint32_t s_manual_sample_counter = 0U;

/* --------------------------------------------------------------------------
 * Thread-Safe UART Output Helper
 * -------------------------------------------------------------------------- */

/**
 * @brief Write a string to the console UART, guarded by a mutex once running.
 */
static void rtos_uart_puts(const char *s)
{
    if (s == NULL) {
        return;
    }

    if ((s_uart_mutex != NULL) && (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING)) {
        if (xSemaphoreTake(s_uart_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            MSS_UART_polled_tx_string(APP_UART, (const uint8_t *)s);
            (void)xSemaphoreGive(s_uart_mutex);
            return;
        }
    }

    MSS_UART_polled_tx_string(APP_UART, (const uint8_t *)s);
}

/* --------------------------------------------------------------------------
 * Statistics & Task Inspection Helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Convert a FreeRTOS eTaskState enum into a readable label.
 */
static const char *rtos_task_state_str(eTaskState st)
{
    switch (st) {
        case eRunning:   return "RUNNING";
        case eReady:     return "READY";
        case eBlocked:   return "BLOCKED";
        case eSuspended: return "SUSPENDED";
        case eDeleted:   return "DELETED";
        default:         return "INVALID";
    }
}

/**
 * @brief Print system tick, heap usage, and stack watermarks for tracked tasks.
 */
static void cli_print_stats(void)
{
    char line[192];
    TickType_t ticks = xTaskGetTickCount();
    unsigned long uptime_ms = (unsigned long)(ticks * portTICK_PERIOD_MS);
    size_t free_heap = xPortGetFreeHeapSize();
    size_t min_free_heap = xPortGetMinimumEverFreeHeapSize();

    rtos_uart_puts("\r\n--- FreeRTOS Runtime Statistics ---\r\n");
    snprintf(line, sizeof(line),
             "Ticks        : %lu (%lu ms uptime)\r\n"
             "Heap Free    : %u bytes\r\n"
             "Heap Min Ever: %u bytes\r\n"
             "Telem Period : %lu ms\r\n",
             (unsigned long)ticks,
             uptime_ms,
             (unsigned int)free_heap,
             (unsigned int)min_free_heap,
             (unsigned long)s_telem_period_ms);
    rtos_uart_puts(line);

#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
    rtos_uart_puts("Task Stack High-Water Marks (words remaining):\r\n");
    if (s_heartbeat_handle != NULL) {
        snprintf(line, sizeof(line), "  heartbeat : %u words\r\n",
                 (unsigned int)uxTaskGetStackHighWaterMark(s_heartbeat_handle));
        rtos_uart_puts(line);
    }
    if (s_telem_handle != NULL) {
        snprintf(line, sizeof(line), "  telem_tx  : %u words\r\n",
                 (unsigned int)uxTaskGetStackHighWaterMark(s_telem_handle));
        rtos_uart_puts(line);
    }
    if (s_logger_handle != NULL) {
        snprintf(line, sizeof(line), "  evt_log   : %u words\r\n",
                 (unsigned int)uxTaskGetStackHighWaterMark(s_logger_handle));
        rtos_uart_puts(line);
    }
    if (s_cli_handle != NULL) {
        snprintf(line, sizeof(line), "  cli_task  : %u words\r\n",
                 (unsigned int)uxTaskGetStackHighWaterMark(s_cli_handle));
        rtos_uart_puts(line);
    }
#else
    rtos_uart_puts("Set INCLUDE_uxTaskGetStackHighWaterMark=1 in FreeRTOSConfig.h for stack WMs.\r\n");
#endif
    rtos_uart_puts("-----------------------------------\r\n");
}

/**
 * @brief Print task handles, priorities, and states.
 */
static void cli_print_tasks(void)
{
    char line[160];
    struct {
        const char *name;
        TaskHandle_t handle;
    } entries[] = {
        { "heartbeat", s_heartbeat_handle },
        { "telem_tx",  s_telem_handle },
        { "evt_log",   s_logger_handle },
        { "cli_task",  s_cli_handle }
    };

    rtos_uart_puts("\r\n--- Application Tasks ---\r\n");
    for (size_t i = 0U; i < (sizeof(entries) / sizeof(entries[0])); ++i) {
        TaskHandle_t h = entries[i].handle;
        if (h != NULL) {
            UBaseType_t prio = 0U;
            const char *st_name = "N/A";
#if (INCLUDE_uxTaskPriorityGet == 1)
            prio = uxTaskPriorityGet(h);
#endif
#if (INCLUDE_eTaskGetState == 1)
            st_name = rtos_task_state_str(eTaskGetState(h));
#endif
            snprintf(line, sizeof(line), "  %-10s | prio=%u | state=%s\r\n",
                     entries[i].name, (unsigned int)prio, st_name);
        } else {
            snprintf(line, sizeof(line), "  %-10s | <not created>\r\n", entries[i].name);
        }
        rtos_uart_puts(line);
    }
    rtos_uart_puts("-------------------------\r\n");
}

/* --------------------------------------------------------------------------
 * CLI Command Parser
 * -------------------------------------------------------------------------- */

/**
 * @brief Print available CLI commands.
 */
static void cli_print_help(void)
{
    rtos_uart_puts("\r\nCommands:\r\n"
                   "  help               - Show this command list\r\n"
                   "  stats              - Print tick, heap, and stack statistics\r\n"
                   "  tasks              - Show task priorities and states\r\n"
                   "  led on|off|toggle  - Control board LED\r\n"
                   "  sample             - Trigger an immediate telemetry sample event\r\n"
                   "  period <ms>        - Set telemetry interval (200..10000 ms)\r\n\r\n");
}

/**
 * @brief Execute a single trimmed CLI command line.
 */
static void cli_execute_line(char *cmd_line)
{
    char resp[128];

    /* Trim leading whitespace */
    while ((*cmd_line == ' ') || (*cmd_line == '\t')) {
        cmd_line++;
    }

    /* Trim trailing whitespace */
    size_t len = strlen(cmd_line);
    while ((len > 0U) &&
           ((cmd_line[len - 1U] == ' ') || (cmd_line[len - 1U] == '\t'))) {
        cmd_line[--len] = '\0';
    }

    if (len == 0U) {
        return;
    }

    if (strcmp(cmd_line, "help") == 0) {
        cli_print_help();
    } else if (strcmp(cmd_line, "stats") == 0) {
        cli_print_stats();
    } else if (strcmp(cmd_line, "tasks") == 0) {
        cli_print_tasks();
    } else if (strcmp(cmd_line, "led toggle") == 0) {
        board_led_toggle();
        rtos_uart_puts("[CLI] LED toggled.\r\n");
    } else if (strcmp(cmd_line, "led on") == 0) {
        board_led_set(1U);
        rtos_uart_puts("[CLI] LED set ON.\r\n");
    } else if (strcmp(cmd_line, "led off") == 0) {
        board_led_set(0U);
        rtos_uart_puts("[CLI] LED set OFF.\r\n");
    } else if (strcmp(cmd_line, "sample") == 0) {
        if (s_event_queue != NULL) {
            uint32_t seq = ++s_manual_sample_counter;
            demo_event_t evt = {
                .type = DEMO_EVT_TELEMETRY_SAMPLE,
                .seq = seq,
                .tick = xTaskGetTickCount(),
                .simulated_millivolts = 1250 + (int32_t)((seq % 10U) * 50),
                .on_demand = 1U
            };
            if (xQueueSend(s_event_queue, &evt, pdMS_TO_TICKS(50)) == pdTRUE) {
                rtos_uart_puts("[CLI] Queued on-demand telemetry sample.\r\n");
            } else {
                rtos_uart_puts("[CLI] Queue full; sample dropped.\r\n");
            }
        }
    } else if (strncmp(cmd_line, "period ", 7) == 0) {
        unsigned long val = strtoul(cmd_line + 7, NULL, 10);
        if (val < TELEM_PERIOD_MIN_MS) {
            val = TELEM_PERIOD_MIN_MS;
        } else if (val > TELEM_PERIOD_MAX_MS) {
            val = TELEM_PERIOD_MAX_MS;
        }
        s_telem_period_ms = (uint32_t)val;
        snprintf(resp, sizeof(resp), "[CLI] Telemetry period updated to %lu ms.\r\n",
                 (unsigned long)s_telem_period_ms);
        rtos_uart_puts(resp);
    } else {
        snprintf(resp, sizeof(resp), "[CLI] Unknown command: '%s' (type 'help')\r\n", cmd_line);
        rtos_uart_puts(resp);
    }
}

/* --------------------------------------------------------------------------
 * Software Timer Callback
 * -------------------------------------------------------------------------- */

/**
 * @brief Periodic 5-second timer callback posting a status summary event.
 */
static void status_timer_callback(TimerHandle_t xTimer)
{
    (void)xTimer;
    static uint32_t timer_count = 0U;

    if (s_event_queue != NULL) {
        demo_event_t evt = {
            .type = DEMO_EVT_TIMER_TICK,
            .seq = ++timer_count,
            .tick = xTaskGetTickCount(),
            .simulated_millivolts = 0,
            .on_demand = 0U
        };
        (void)xQueueSend(s_event_queue, &evt, 0U);
    }
}

/* --------------------------------------------------------------------------
 * FreeRTOS Tasks
 * -------------------------------------------------------------------------- */

/**
 * @brief Periodic heartbeat task toggling the board LED and logging tick status.
 */
static void heartbeat_task(void *pvParameters)
{
    (void)pvParameters;
    uint32_t count = 0U;
    char msg[128];

    rtos_uart_puts("[RTOS] Heartbeat task started.\r\n");

    for (;;) {
        APP_LED_TOGGLE();

        if (s_event_queue != NULL) {
            demo_event_t evt = {
                .type = DEMO_EVT_HEARTBEAT,
                .seq = count,
                .tick = xTaskGetTickCount(),
                .simulated_millivolts = 0,
                .on_demand = 0U
            };
            (void)xQueueSend(s_event_queue, &evt, pdMS_TO_TICKS(10));
        }

        snprintf(msg, sizeof(msg), "[RTOS] Tick %lu ms | Heartbeat #%lu\r\n",
                 (unsigned long)(xTaskGetTickCount() * portTICK_PERIOD_MS),
                 (unsigned long)count++);
        rtos_uart_puts(msg);

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

/**
 * @brief Producer task pushing periodic simulated telemetry samples onto the queue.
 */
static void telemetry_producer_task(void *pvParameters)
{
    (void)pvParameters;
    uint32_t sample_id = 0U;
    int32_t mv = 1000;

    rtos_uart_puts("[RTOS] Telemetry producer task started.\r\n");

    for (;;) {
        mv += 25;
        if (mv > 1800) {
            mv = 1000;
        }

        if (s_event_queue != NULL) {
            demo_event_t evt = {
                .type = DEMO_EVT_TELEMETRY_SAMPLE,
                .seq = ++sample_id,
                .tick = xTaskGetTickCount(),
                .simulated_millivolts = mv,
                .on_demand = 0U
            };
            (void)xQueueSend(s_event_queue, &evt, pdMS_TO_TICKS(50));
        }

        vTaskDelay(pdMS_TO_TICKS(s_telem_period_ms));
    }
}

/**
 * @brief Consumer task draining queue events and printing telemetry & periodic stats.
 */
static void event_logger_task(void *pvParameters)
{
    (void)pvParameters;
    demo_event_t evt;
    char msg[192];

    rtos_uart_puts("[RTOS] Event logger task started.\r\n");

    for (;;) {
        if (xQueueReceive(s_event_queue, &evt, portMAX_DELAY) == pdTRUE) {
            unsigned long ms = (unsigned long)(evt.tick * portTICK_PERIOD_MS);

            switch (evt.type) {
                case DEMO_EVT_TELEMETRY_SAMPLE:
                    snprintf(msg, sizeof(msg),
                             "[EVT%s] Sample #%lu @ %lu ms -> %ld mV\r\n",
                             (evt.on_demand != 0U) ? "-CLI" : "",
                             (unsigned long)evt.seq,
                             ms,
                             (long)evt.simulated_millivolts);
                    rtos_uart_puts(msg);
                    break;

                case DEMO_EVT_TIMER_TICK: {
                    size_t free_heap = xPortGetFreeHeapSize();
#if (INCLUDE_uxTaskGetStackHighWaterMark == 1)
                    UBaseType_t hb_wm = (s_heartbeat_handle != NULL)
                        ? uxTaskGetStackHighWaterMark(s_heartbeat_handle) : 0U;
                    UBaseType_t log_wm = (s_logger_handle != NULL)
                        ? uxTaskGetStackHighWaterMark(s_logger_handle) : 0U;
#else
                    UBaseType_t hb_wm = 0U;
                    UBaseType_t log_wm = 0U;
#endif
                    snprintf(msg, sizeof(msg),
                             "[TMR] 5s status #%lu @ %lu ms | Heap free: %u B | Stack WM (hb/log): %u/%u words\r\n",
                             (unsigned long)evt.seq,
                             ms,
                             (unsigned int)free_heap,
                             (unsigned int)hb_wm,
                             (unsigned int)log_wm);
                    rtos_uart_puts(msg);
                    break;
                }

                case DEMO_EVT_HEARTBEAT:
                default:
                    break;
            }
        }
    }
}

/**
 * @brief Interactive UART console task reading line-based commands over APP_UART.
 */
static void cli_task(void *pvParameters)
{
    (void)pvParameters;
    char line[CLI_LINE_MAX_LEN];
    size_t idx = 0U;
    uint8_t rx_byte = 0U;
    int32_t rx_count = 0;

    rtos_uart_puts("[CLI] Interactive UART CLI ready. Type 'help' and press Enter.\r\n> ");

    for (;;) {
        rx_count = MSS_UART_get_rx(APP_UART, &rx_byte, 1U);
        if (rx_count > 0) {
            char ch = (char)rx_byte;

            if ((ch == '\r') || (ch == '\n')) {
                rtos_uart_puts("\r\n");
                line[idx] = '\0';
                cli_execute_line(line);
                idx = 0U;
                rtos_uart_puts("> ");
            } else if ((ch == '\b') || (ch == 0x7FU)) {
                /* Handle backspace / DEL with local echo */
                if (idx > 0U) {
                    idx--;
                    rtos_uart_puts("\b \b");
                }
            } else if (idx < (CLI_LINE_MAX_LEN - 1U)) {
                line[idx++] = ch;
                /* Echo typed character back to terminal */
                char echo[2] = { ch, '\0' };
                rtos_uart_puts(echo);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(CLI_POLL_DELAY_MS));
        }
    }
}

/* --------------------------------------------------------------------------
 * FreeRTOS Diagnostic & Error Hooks
 * -------------------------------------------------------------------------- */

/**
 * @brief Called when FreeRTOS detects a task stack overflow.
 */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    taskDISABLE_INTERRUPTS();
    rtos_uart_puts("\r\n[RTOS FATAL] Stack overflow in task: ");
    if (pcTaskName != NULL) {
        rtos_uart_puts(pcTaskName);
    }
    rtos_uart_puts("\r\n");
    for (;;) {
    }
}

/**
 * @brief Called when pvPortMalloc() fails due to insufficient heap memory.
 */
void vApplicationMallocFailedHook(void)
{
    taskDISABLE_INTERRUPTS();
    rtos_uart_puts("\r\n[RTOS FATAL] pvPortMalloc failed!\r\n");
    for (;;) {
    }
}

/**
 * @brief Called when a FreeRTOS `configASSERT()` condition evaluates to false.
 */
void vAssertCalled(void)
{
    taskDISABLE_INTERRUPTS();
    rtos_uart_puts("\r\n[RTOS FATAL] configASSERT() failed!\r\n");
    for (;;) {
    }
}

/* --------------------------------------------------------------------------
 * Trap Vector, IPC, Task & Scheduler Initialization
 * -------------------------------------------------------------------------- */

/**
 * @brief Point RISC-V mtvec to FreeRTOS's direct-mode trap handler.
 */
static void rtos_install_trap_vector(void)
{
    uintptr_t handler_addr = ((uintptr_t)freertos_risc_v_trap_handler) & ~0x3ULL;
    write_csr(mtvec, handler_addr);
}

/**
 * @brief Create RTOS primitives, software timer, and application tasks.
 */
static void rtos_create_objects_and_tasks(void)
{
    s_uart_mutex = xSemaphoreCreateMutex();
    s_event_queue = xQueueCreate(16U, sizeof(demo_event_t));

    s_status_timer = xTimerCreate(
        "status_tmr",
        pdMS_TO_TICKS(5000),
        pdTRUE,
        NULL,
        status_timer_callback
    );

    if ((s_uart_mutex == NULL) || (s_event_queue == NULL) || (s_status_timer == NULL)) {
        rtos_uart_puts("[RTOS FATAL] Failed to allocate mutex, queue, or timer.\r\n");
        for (;;) {
        }
    }

    if (xTimerStart(s_status_timer, 0U) != pdPASS) {
        rtos_uart_puts("[RTOS FATAL] Failed to start status timer.\r\n");
        for (;;) {
        }
    }

    if ((xTaskCreate(heartbeat_task, "heartbeat", 512U, NULL,
                     tskIDLE_PRIORITY + 2, &s_heartbeat_handle) != pdPASS) ||
        (xTaskCreate(telemetry_producer_task, "telem_tx", 512U, NULL,
                     tskIDLE_PRIORITY + 2, &s_telem_handle) != pdPASS) ||
        (xTaskCreate(event_logger_task, "evt_log", 512U, NULL,
                     tskIDLE_PRIORITY + 1, &s_logger_handle) != pdPASS) ||
        (xTaskCreate(cli_task, "cli_task", 768U, NULL,
                     tskIDLE_PRIORITY + 1, &s_cli_handle) != pdPASS)) {
        rtos_uart_puts("[RTOS FATAL] Failed to create demo tasks.\r\n");
        for (;;) {
        }
    }
}

/**
 * @brief Configure FreeRTOS trap handling, create demo objects/tasks, and start scheduler.
 */
void app_rtos_init_and_start(void)
{
    rtos_install_trap_vector();
    rtos_create_objects_and_tasks();

    rtos_uart_puts("[RTOS] Starting scheduler...\r\n");
    vTaskStartScheduler();

    rtos_uart_puts("[RTOS FATAL] Scheduler exited!\r\n");
    for (;;) {
    }
}