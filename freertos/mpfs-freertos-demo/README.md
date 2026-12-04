# PolarFire SoC FreeRTOS CLI & Statistics Demo

This application runs on a PolarFire SoC hart (`U54_1`) and showcases a multi-task **FreeRTOS** design with an interactive UART command-line interface (CLI), runtime heap and stack statistics, a message queue, a mutex-protected console UART, an auto-reload software timer, and fatal error hooks.

---

## 1. Architecture & Tasks

The application separates board-level hardware definitions (`board_config.h` and `board_init.c`) from FreeRTOS initialization, synchronization primitives, and tasks (`rtos_init.c`).

### RTOS Objects & Primitives
* **Event Queue (`s_event_queue`)**: A 16-entry queue carrying `demo_event_t` structures by value (`DEMO_EVT_HEARTBEAT`, `DEMO_EVT_TELEMETRY_SAMPLE`, `DEMO_EVT_TIMER_TICK`).
* **UART Mutex (`s_uart_mutex`)**: Serializes console output across tasks once the FreeRTOS scheduler is running, falling back to direct polled UART writes before scheduler startup or inside fatal hooks.
* **Periodic Software Timer (`s_status_timer`)**: An auto-reload timer (`5000 ms` period) handled by the FreeRTOS timer daemon task that enqueues `DEMO_EVT_TIMER_TICK` events.
* **Trap Vector & Fatal Hooks**: Installs `freertos_risc_v_trap_handler` into `mtvec` before calling `vTaskStartScheduler()`, and defines `vApplicationStackOverflowHook()` and `vApplicationMallocFailedHook()`.

### Application Tasks
1. **`heartbeat` (`heartbeat_task`)**
   * Wakes every `1000 ms` via `vTaskDelay(pdMS_TO_TICKS(1000))`.
   * Toggles the board LED via `APP_LED_TOGGLE()`, enqueues a heartbeat event, and logs the current tick/elapsed time and heartbeat sequence number.
2. **`telem_tx` (`telemetry_producer_task`)**
   * Periodically generates simulated voltage readings (`1000 mV` to `1800 mV` in `+25 mV` steps, wrapping back to `1000 mV`) and posts `DEMO_EVT_TELEMETRY_SAMPLE` events to `s_event_queue`.
   * Sleeps for `s_telem_period_ms` (`2000 ms` by default, adjustable dynamically from the CLI).
3. **`evt_log` (`event_logger_task`)**
   * Blocks on `xQueueReceive(s_event_queue, &evt, portMAX_DELAY)`.
   * Prints telemetry samples (`[EVT]` or `[EVT-CLI]` for on-demand samples) and prints a periodic 5-second health summary (`[TMR]`) containing free heap bytes and stack high-water marks.
4. **`cli_task` (`cli_task`)**
   * Reads incoming characters from `APP_UART` (`MSS_UART_get_rx()`), supports backspace/DEL editing and local echo, and dispatches complete lines on `\r` or `\n`.
   * Sleeps briefly (`CLI_POLL_DELAY_MS`) when no character is available so other tasks and the idle/timer daemon tasks can run smoothly.

---

## 2. Interactive UART CLI Commands

Connect a serial terminal to the board's application UART (`APP_UART`, configured in `board_config.h`, e.g., `MMUART4` at `115200` baud) and type any of the following commands followed by **Enter**:

| Command | Description |
| :--- | :--- |
| `help` | Prints the list of supported CLI commands. |
| `stats` | Prints current tick count, uptime (ms), free heap (`xPortGetFreeHeapSize()`), minimum ever free heap (`xPortGetMinimumEverFreeHeapSize()`), active telemetry period, and task stack high-water marks (`uxTaskGetStackHighWaterMark()`). |
| `tasks` | Displays tracked task names, priorities (`uxTaskPriorityGet()`), and states (`eTaskGetState()`). |
| `led on` / `led off` / `led toggle` | Drives or toggles the board LED using `board_led_set()` / `board_led_toggle()`. |
| `sample` | Immediately enqueues an on-demand `DEMO_EVT_TELEMETRY_SAMPLE` event (`[EVT-CLI]`). |
| `period <ms>` | Updates the `telem_tx` delay interval, clamped to `200..10000` ms. |

---

## 3. Relevant `FreeRTOSConfig.h` Settings

Ensure your `FreeRTOSConfig.h` enables the kernel features and optional APIs used by this demo:

```c
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_MUTEXES                       1
#define configUSE_TIMERS                        1
#define configTIMER_TASK_PRIORITY               ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                10
#define configTIMER_TASK_STACK_DEPTH            ( 512 )

#define configCHECK_FOR_STACK_OVERFLOW          2
#define configUSE_MALLOC_FAILED_HOOK            1

#define INCLUDE_vTaskDelay                      1
#define INCLUDE_uxTaskGetStackHighWaterMark       1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_eTaskGetState                   1
#define INCLUDE_xTaskGetSchedulerState          1
#define INCLUDE_xTimerPendFunctionCall          1
```

---

## 4. Build & Bring-Up Notes

* **CLINT Timer on Hart 1 (`U54_1`)**: `configMTIMECMP_BASE_ADDRESS` is set to `CLINT_CTRL_ADDR + 0x4000UL` (`0x02004000UL`) because the FreeRTOS RISC-V `port.c` adds `ulHartId * sizeof(uint64_t)` (`1 * 8 = 8`), targeting `0x02004008UL` for hart 1 while `configMTIME_BASE_ADDRESS` points to `0x0200BFF8UL` at a `1 MHz` (`1000000UL`) clock.
* **Heap Sizing**: Because this demo creates a mutex, queue, software timer/daemon task, and four application tasks, monitor `Heap Free` and `Heap Min Ever` via `stats`—especially on memory-constrained targets such as `MEM_TARGET_LIM`—and increase `configTOTAL_HEAP_SIZE` if needed.