# PolarFire SoC FreeRTOS + lwIP Network Engine

A multi-port Ethernet networking, web dashboard, and UART CLI application running on hart `U54_1` of the Microchip PolarFire SoC Discovery Kit (`mpfs-disco-kit`) using FreeRTOS and lwIP.

Used Latest version of lwip  v2.2 and the freertos v13.1


### **Simple MAC Status & LED Control Web Page**

A lightweight web interface served through the custom lwIP filesystem (fs\_open, fs\_close, fs\_read, fs\_bytes\_left) that displays live MAC interface details and lets you control the board LED while logging commands to UART (APP\_UART / MMUART4) and the web console buffer (g\_web\_log\_buf).

#### **Key Capabilities**

> * **MAC Interface Status:** Shows the network interface name (e0), MAC address (00:04:A3:11:22:30), IPv4 address, link state (UP / DOWN), and negotiated link speed (10 Mbps, 100 Mbps, or 1000 Mbps).  
> * **LED Control:** Provides /led\_toggle, /led\_on, and /led\_off actions mapped to GPIO2\_LO pin MSS\_GPIO\_17 via board\_led\_set() and board\_led\_toggle(), respecting BOARD\_LED\_ACTIVE\_HIGH polarity.  
> * **Command & UART Logging:** Records incoming web LED actions and state transitions through log\_msg() so commands appear on MMUART4 (115200 8N1) and inside the web command log box.

#### **Hardware & Configuration Hooks**

> * **Board LED & UART (board\_config.h / board\_init.c):** Configures BOARD\_LED\_GPIO (GPIO2\_LO), BOARD\_LED\_PERIPH (MSS\_PERIPH\_GPIO2), BOARD\_LED\_PIN (MSS\_GPIO\_17), BOARD\_LED\_ACTIVE\_HIGH (1U), and APP\_UART (\&g\_mss\_uart4\_lo).  
> * **Shared Control (app\_shared.h / app\_shared.c):** Tracks g\_led\_state and exposes set\_led\_state(bool on) and toggle\_led\_state() to drive board\_led\_set() and emit \[WEB CMD\] / \[CMD\] LED \-\> ... messages.  
> * **Web Handler (web\_dashboard.c):** Uses a 4096-byte g\_html\_buf buffer in fs\_open() to process LED paths and render the status table, action links, and command log.



---

## Architecture Overview

- **Hardware Abstraction (`mac_hw.h`, `mac_hw.c`)**: Configures MSS Ethernet MAC instance(s), PHY/MDIO hooks, 16-byte aligned DMA RX/TX buffers, PLIC interrupts, link status queries, and frame transmission (`mac_hw_send_frame`).
- **Network Stack & RTOS Workers (`net_tasks.h`, `net_tasks.c`)**:
  - Encapsulates per-port state in `net_port_t` with lock-free SPSC ring buffers (`rx_raw_queue`) and binary semaphores (`rx_sem`) to hand frames safely from RX ISR context (`on_rx_from_isr`) to per-port `eth_rx_task` workers.
  - Initializes lwIP (`tcpip_init` / `tcpip_thread`), registers `netif` interfaces, applies static IPv4 settings with optional DHCP discovery and fallback timeout (`DHCP_FALLBACK_SEC`), and starts `httpd` (port 80) and `lwiperf` (port 5001).
  - Runs `phy_monitor_task` every second to track PHY link state transitions and DHCP lease/fallback status.
- **Shared Logging (`app_shared.h`, `app_shared.c`)**: Provides `log_msg()` to emit messages simultaneously to the polled UART console (`APP_UART`) and a rolling 2 KB web log buffer (`g_web_log_buf`), while `g_debug_monitor` toggles optional RX packet inspection summaries.
- **Interactive UART CLI (`uart_cli.h`, `uart_cli.c`)**: Runs `cli_task` to support `help`, `status [port]`, `monitor <on|off>`, `dhcp [port]`, `ping <ip>`, and `arp <ip> [port]`, and logs `lwiperf` bandwidth reports via `my_iperf_report_cb`.
- **Dynamic Web Dashboard (`web_dashboard.c`)**: Implements lwIP `httpd` custom filesystem callbacks (`fs_open`, `fs_close`, `fs_read`, `fs_bytes_left`) to serve a live HTML dashboard showing port/MAC/IPv4/DHCP details, PHY status, Tx/Rx frame counters, live console output, and FreeRTOS heap/task stack watermarks.
- **Modular Middleware Makefiles (`middleware.mk`, `middleware/freertos.mk`, `middleware/lwip.mk`)**: Separates FreeRTOS and lwIP source/include lists and filters out stock `middleware/lwip/apps/http/fs.c` to avoid symbol collisions with `web_dashboard.c`.

---

## Changelog




### 1. Code Documentation & Header Visibility
- Added detailed Doxygen/inline comments across `net_tasks.c`, `mac_hw.h`, `mac_hw.c`, `app_shared.h`, `app_shared.c`, `uart_cli.h`, `uart_cli.c`, `web_dashboard.c`, and `u54_1.c` explaining structs, buffers, callbacks, helpers, and FreeRTOS tasks.
- Included `"mac_hw.h"` in `net_tasks.h` / `net_tasks.c`, updated `net_tasks.h` to declare `net_lwip_init()` (replacing the older `low_level_init()` declaration), and included `FreeRTOS.h` and `task.h` in `uart_cli.c`.

### 2. Build System & Linker Fixes
- Created `middleware/lwip.mk` and updated `middleware/freertos.mk` and `middleware/middleware.mk` to keep lwIP and FreeRTOS build rules modular.
- Filtered out `middleware/lwip/apps/http/fs.c` (`LWIP_EXCLUDE_C`) so custom filesystem handlers (`fs_open`, `fs_close`, `fs_read`, `fs_bytes_left`) in `web_dashboard.c` link cleanly without multiple-definition errors.

### 3. Web Dashboard Rendering, Controls & Diagnostics
- Expanded `g_html_buf` to `16384` bytes and added `append_html()` to clamp buffer offsets when `vsnprintf` truncates, preventing garbled/sliced HTML around UI controls.
- Fixed Tx/Rx frame counter format specifiers to `%lu` with `(unsigned long)` casts and cast `file->len` to `(int)used` to match `struct fs_file`.
- Added `append_html_escaped()` when rendering `g_web_log_buf` inside `<div class='terminal'>` so console messages (including ICMP ping replies printed via `log_msg()`) render cleanly in the browser.
- Removed ARP and Ping UI controls from the web dashboard, retained the Traffic Inspector (`ON` / `OFF`) and `Clear Log` actions, and switched action links to dedicated paths (`/monitor_on`, `/monitor_off`, `/clear_log`) handled in `handle_dashboard_action()`.

---

## Configuration Settings Guide

### FreeRTOS Configuration (`FreeRTOSConfig.h`)

Ensure your `FreeRTOSConfig.h` supports dynamic task/queue/semaphore creation, runtime task inspection, and RISC-V CLINT/PLIC interrupt handling:

| Setting | Recommended / Required Value | Purpose in This Application |
| :--- | :--- | :--- |
| `configUSE_PREEMPTION` | `1` | Allows high-priority tasks (`ETH_RX_<i>`, `tcpip_thread`, `PHY_MON`) to preempt lower-priority tasks (`CLI_TASK`). |
| `configSUPPORT_DYNAMIC_ALLOCATION` | `1` | Required for `xTaskCreate()`, `xSemaphoreCreateBinary()`, and `pvPortMalloc()` (e.g., task status array in `web_dashboard.c`). |
| `configTOTAL_HEAP_SIZE` | Large enough for RTOS + lwIP + task stacks (e.g., `65536`–`131072+` depending on DDR/L2 allocation) | Backing pool for `heap_4.c` dynamic allocations. |
| `configUSE_TRACE_FACILITY` | `1` | Required by `uxTaskGetSystemState()` in `web_dashboard.c` to report task states, priorities, IDs, and stack watermarks. |
| `configUSE_TIMERS` | `1` | Supports FreeRTOS timers / lwIP timer scheduling where enabled. |
| `configCHECK_FOR_STACK_OVERFLOW` | `2` | Triggers `vApplicationStackOverflowHook()` in `u54_1.c` if any task stack overflows. |
| `configUSE_MALLOC_FAILED_HOOK` | `1` | Triggers `vApplicationMallocFailedHook()` in `u54_1.c` on allocation failure. |
| `configMAX_PRIORITIES` | `>= 5` (e.g., `7` or `8`) | Accommodates `configMAX_PRIORITIES - 1` for `ETH_RX_<i>` alongside `tcpip_thread` and monitor/CLI tasks. |
| `configTICK_RATE_HZ` | `1000` (1 ms tick) | Gives clean millisecond resolution for `pdMS_TO_TICKS()` and second-accurate uptime/`phy_monitor_task` timing. |
| `configMAX_TASK_NAME_LEN` | `>= 16` | Safely holds task names such as `"ETH_RX_0"`, `"PHY_MON"`, `"CLI_TASK"`, and `"tcpip_thread"`. |

### lwIP Configuration (`lwipopts.h`)

Ensure your `lwipopts.h` enables RTOS integration (`NO_SYS = 0`), TCP/IP thread messaging, DHCP, raw ICMP sockets, HTTP server, and iPerf server:

| Setting | Recommended / Required Value | Purpose in This Application |
| :--- | :--- | :--- |
| `NO_SYS` | `0` | Enables multi-threaded OS mode with `tcpip_thread` and `tcpip_init()`. |
| `LWIP_SOCKET` / `LWIP_NETCONN` | `0` or `1` (set to `0` if unused to save RAM) | Application uses the lwIP raw/callback API (`netif`, `etharp`, `raw`, `httpd`, `lwiperf`). |
| `TCPIP_THREAD_STACKSIZE` | `2048`–`4096` (in stack units per port) | Provides sufficient stack for `tcpip_thread` processing Ethernet, IPv4, ARP, ICMP, TCP, DHCP, HTTP, and iPerf. |
| `TCPIP_THREAD_PRIO` | High priority (e.g., `configMAX_PRIORITIES - 2`) | Keeps protocol stack processing responsive without starving RX/CLI tasks. |
| `TCPIP_MBOX_SIZE` / `DEFAULT_ACCEPTMBOX_SIZE` / `DEFAULT_RAW_RECVMBOX_SIZE` | `16`–`32` | Mailbox depths for posting packets and callbacks to `tcpip_thread`. |
| `LWIP_DHCP` | `1` | Enables `dhcp_start()`, `dhcp_stop()`, and `dhcp_supplied_address()` in `net_tasks.c` and `web_dashboard.c`. |
| `LWIP_RAW` | `1` | Required for `raw_new(IP_PROTO_ICMP)` used by the CLI `ping` command in `uart_cli.c`. |
| `LWIP_ICMP` | `1` | Enables ICMP echo request/reply handling. |
| `LWIP_NETIF_LINK_CALLBACK` / `LWIP_NETIF_STATUS_CALLBACK` | `1` | Supports `netif_set_link_up()`, `netif_set_link_down()`, and `netif_set_up()`. |
| `PBUF_POOL_SIZE` & `PBUF_POOL_BUFSIZE` | e.g., `32`–`64` pools, `>= 1536` bytes | Ensures `pbuf_alloc(PBUF_RAW, len, PBUF_POOL)` in `eth_rx_task` can allocate full-size Ethernet frames. |
| `MEM_SIZE` | e.g., `16384`–`65536` | lwIP internal heap size for `pbuf` RAM allocations, PCBs, and iPerf structures. |
| `HTTPD_USE_CUSTOM_FSDATA` | `1` | Pairs with excluding stock `fs.c` in `middleware/lwip.mk` so `web_dashboard.c` serves dynamic pages. |

---

## Building & Running

```bash
cd /home/jijeesh/git/mpfs-reference-examples/mpfs-RTOS/mpfs-ethernet-lwip-freertosv3
make ddr-release
```

Flash the resulting `build/mpfs-disco-kit/ddr-release/mpfs-freertos.elf` image to the PolarFire SoC Discovery Kit, connect to the UART console at `115200 8N1`, and browse to the board's IPv4 address on port `80`.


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