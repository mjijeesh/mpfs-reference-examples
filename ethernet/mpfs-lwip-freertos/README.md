# Ethernet Demo Design on PolarFire SoC Icicle Kit & Discovery Kit — FreeRTOS + lwIP

`mpfs-FreeRTOS-lwip-dualmac` is a RISC-V Ethernet reference application for the Microchip PolarFire SoC family built on `mpfs_hal`, FreeRTOS (`NO_SYS = 0`), and the lwIP TCP/IP stack. Tested on the PolarFire SoC Icicle Kit (dual VSC8662 TBI/SGMII interfaces `e0` and `e1`) and adapted for single-port operation on the PolarFire SoC Discovery Kit, it runs on external DDR4 memory (`ddr-release`) as the recommended build target because the memory footprint of FreeRTOS, lwIP, and the Ethernet DMA buffers exceeds what fits comfortably in the 512 KiB on-chip L2-LIM region.

Out of the box, the application provides DHCPv4 client discovery with a 10-second static IPv4 fallback, source-IP outbound interface routing (`LWIP_HOOK_IP4_ROUTE_SRC`), an embedded HTTP web dashboard (TCP port 80) with LED control and a live UART/command log, an iPerf TCP bandwidth server (TCP port 5001), and an interactive UART CLI (`eth-cli>`) supporting `help`, `status`, `monitor`, `dhcp`, `arp`, and `ping`.

---

## 1. Concepts & Terminology

* **RTOS (`NO_SYS = 0`):** Unlike bare-metal superloops (`NO_SYS = 1`), FreeRTOS schedules preemptive threads (`tcpip_thread`, per-port `ETH_RX_<i>` tasks, `PHY_MON`, `CLI_TASK`, and software timers) using tick interrupts and synchronization primitives.
* **lwIP (Lightweight IP):** A compact open-source TCP/IP stack run in OS mode here (`NO_SYS = 0`), where protocol processing and timers execute inside `tcpip_thread`.
* **HSS (Hart Software Services):** The bootloader running on the PolarFire SoC E51 monitor core that initializes clocks/DDR4 and loads/starts application harts (such as `U54_1`).
* **MAC (`GEM0` / `GEM1`) & PHY:** PolarFire SoC's Gigabit Ethernet MACs handle Ethernet framing and DMA, while the board PHY translates MAC signals to the RJ45 Ethernet interface.
* **MDIO (Management Data Input/Output):** The management serial bus used to read/write PHY and PCS registers.
* **PLIC & CLINT:** On PolarFire SoC, PLIC routes external peripheral interrupts (including MAC interrupts) to the hart, while CLINT provides `mtime` (`1 MHz`) and `mtimecmp` for FreeRTOS tick timing.

---

## 2. Hardware Architecture: Icicle Kit (Dual-Port) vs. Discovery Kit (Single-Port)

The codebase uses port descriptors (`NET_PORT_LIST` or single-port `APP_*` fallback) so the same FreeRTOS + lwIP engine can run dual-port on the Icicle Kit or single-port on the Discovery Kit.

| Feature | Icicle Kit — Port 0: `e0` (Port J2 / `GEM1`) | Icicle Kit — Port 1: `e1` (Port J1 / `GEM0`) | Discovery Kit — Single Port |
| :--- | :--- | :--- | :--- |
| **Port Count** | Dual-port (2 interfaces: `e0` and `e1`) | Dual-port (2 interfaces: `e0` and `e1`) | Single-port (1 interface) |
| **MAC & PHY Setup** | `g_mac1` (`0x20112000UL`) with VSC8662 (`phy_addr = 9`, `pcs_phy_addr = 16`) | `g_mac0` (`0x20110000UL`) with VSC8662 (`phy_addr = 8`, `pcs_phy_addr = 16`) | Configured via single-port board descriptor / `APP_*` fallback |
| **MDIO Controller** | Native (`g_mac1`) | **Routed via `g_mac1` (`GEM_MAN_PORT_EN`)** | Native MAC MDIO (unless board descriptor specifies a separate MDIO controller) |
| **Default Interface Role** | Registered first (`netif_default` on port 0) | Secondary port (`e1`) | Single active interface (port 0 / `netif_default`) |

**Software implication:** On the Icicle Kit, both MACs and the shared MDIO path on `g_mac1` must be initialized cleanly. On the Discovery Kit, the board descriptor provides a single port entry (or falls back to the single-port `APP_*` macros when `NET_PORT_LIST` is not defined), spawning one `ETH_RX_0` task and registering one `netif`.

---

## 3. Summary of Design Flow & Setup Flow

### A. Setup & Bring-Up Flow
1. **Board Reset, Clocks & UART (`board_periph_init()` / `u54_1()`):** Clears `SOFT_RESET_CR`, enables subsystem clocks in `SUBBLK_CLOCK_CR`, handles board peripheral/MAC clock and reset setup in `board_init.c`, initializes `PLIC_init()`, sets `mtvec` to `freertos_risc_v_trap_handler`, and brings up `APP_UART` (`115200` 8N1).
2. **Hardware MAC/PHY & DMA Rings (`low_level_init()` in `mac_hw.c`):** Iterates over configured port descriptors (2 on Icicle Kit, 1 on Discovery Kit), ensures `GEM_MAN_PORT_EN` is enabled on the MDIO controller (`mac_hw_prepare_mdio_controller()`), calls `MSS_MAC_init()`, attaches `mac_hw_rx_isr_cb` and `mac_hw_tx_isr_cb`, and pre-posts 16-byte aligned RX DMA buffers (`rx_buf`).
3. **lwIP Stack & RX Worker Tasks (`net_lwip_init()` in `net_tasks.c`):** Allocates per-port `net_port_t` state and binary `rx_sem` semaphores, copies static IPv4 fallbacks, registers `on_rx_from_isr` and `on_tx_from_isr`, calls `tcpip_init(tcpip_init_done_cb, NULL)`, and spawns `ETH_RX_<i>` tasks.
4. **Interface Bring-Up & Services (`tcpip_init_done_cb()` on `tcpip_thread`):** Registers each `netif` via `lwip_netif_init`, sets port `0` as `netif_default`, starts DHCP (`dhcp_start()`) or applies static IP fallback when `LWIP_DHCP=0`, and starts `httpd_init()` (port 80) and `lwiperf_start_tcp_server_default()` (port 5001).
5. **Scheduler & Deferred Interrupts (`u54_1()` + `phy_monitor_task()`):** Creates `PHY_MON` and `CLI_TASK`, starts `vTaskStartScheduler()`, and lets `PHY_MON` enable MAC PLIC interrupts (`mac_hw_enable_irqs(2U)`) after startup before polling link state and DHCP progress.

### B. Runtime Packet & Control Flow
* **RX Path (Hardware ISR -> SPSC Ring -> `ETH_RX_<i>` -> `tcpip_thread`):** `mac_hw_rx_isr_cb` forwards valid frames to `on_rx_from_isr()`, which increments `rx_count`, copies into `rx_raw_queue` (if not full), advances `rx_q_head` with `__sync_synchronize()`, and signals `rx_sem`. `ETH_RX_<i>` wakes up, optionally inspects packets (`inspect_rx_packet()`), copies into a `PBUF_POOL` `pbuf`, and passes it into lwIP via `p->netif.input(buf, &p->netif)`.
* **TX Path (lwIP -> `lwip_mac_output` -> `mac_hw_send_frame` -> DMA Ring):** Outbound `pbuf` chains are linearized into a 16-byte aligned staging buffer in `lwip_mac_output()`, copied into a rotating `tx_buf` slot in `mac_hw_send_frame()`, padded to at least 60 bytes if short, and queued via `MSS_MAC_send_pkt()`; `on_tx_from_isr()` increments `tx_count` on completion.
* **CLI & Supervision (`CLI_TASK` & `PHY_MON`):** `CLI_TASK` polls `APP_UART` and dispatches commands (`help`, `status`, `monitor`, `dhcp`, `arp`, `ping`), while `PHY_MON` monitors link transitions and DHCP lease/timeout state.

---

## 4. Detailed Explanation of Build System, Configuration & Source Files

### Build System (`middleware/*.mk`)
* **`middleware/middleware.mk`:** Aggregates FreeRTOS and lwIP based on `ENABLE_FREERTOS` (`?= 1`) and `ENABLE_LWIP` (`?= 1`) into `MIDDLEWARE_INC_DIRS`, `MIDDLEWARE_SRCS_C`, and `MIDDLEWARE_SRCS_ASM`.
* **`middleware/freertos.mk`:** Collects core FreeRTOS sources (`middleware/FreeRTOS/*.c`), `heap_4.c`, the RISC-V port (`port.c`, `portASM.S`), `RISCV_MTIME_CLINT_no_extensions` headers, and `-DportasmHANDLE_INTERRUPT=handle_m_ext_interrupt`.
* **`middleware/lwip.mk`:** Collects lwIP `core`, `ipv4`, `ipv6`, `api`, and `netif` sources plus `apps/http`, `apps/tftp`, and `apps/lwiperf`. When `ENABLE_FREERTOS == 1`, it adds `contrib/ports/freertos/include` and `contrib/ports/freertos/sys_arch.c`; when `ENABLE_FREERTOS != 1`, it excludes `sys_arch.c`. It also filters out `LWIP_EXCLUDE_C` (such as stock `http/fs.c` when custom `fs_*` handlers are provided).

### Configuration Headers (`FreeRTOSConfig.h` & `lwipopts.h`)
* **`FreeRTOSConfig.h`:**
  * **CLINT & Clock:** Sets `CLINT_CTRL_ADDR` (`0x02000000UL`), `configMTIME_BASE_ADDRESS`, `configMTIMECMP_BASE_ADDRESS`, `configCPU_CLOCK_HZ` (`1000000UL` for PolarFire SoC's 1 MHz `mtime`), and `configTICK_RATE_HZ` (`1000` -> 1 ms tick).
  * **Scheduler, Memory & Hooks:** Configures `configUSE_PREEMPTION = 1`, `configMAX_PRIORITIES = 7`, `configMINIMAL_STACK_SIZE = 512`, `configTOTAL_HEAP_SIZE = 128 * 1024`, `configUSE_MUTEXES = 1`, `configUSE_TIMERS = 1` (`configTIMER_TASK_PRIORITY = configMAX_PRIORITIES - 1`), `configCHECK_FOR_STACK_OVERFLOW = 2`, `configUSE_MALLOC_FAILED_HOOK = 1`, and `configASSERT` calling `vAssertCalled()`.
  * **Interrupt & Diagnostic Macros:** Sets `portasmHANDLE_INTERRUPT` to `handle_m_ext_interrupt`, maps `configPRINT_STRING` to `MSS_UART_polled_tx_string(&(g_mss_uart0_lo), ...)`, disables regression test macros (`configSTART_*_TESTS = 0`), and enables `INCLUDE_uxTaskGetStackHighWaterMark = 1`.
* **`lwipopts.h`:**
  * **OS & Alignment:** Sets `NO_SYS = 0` (FreeRTOS mode), `SYS_LIGHTWEIGHT_PROT = 1`, `MEM_ALIGNMENT = 8` (RV64), `ETH_PAD_SIZE = 0`, and `LWIP_UNALIGNED_OK = 0` to avoid RISC-V unaligned access traps.
  * **Threads, Mailboxes & Protocols:** Configures `tcpip_thread` (`TCPIP_THREAD_STACKSIZE = 4096`, `TCPIP_THREAD_PRIO = configMAX_PRIORITIES - 2`, `TCPIP_MBOX_SIZE = 32`), `DEFAULT_*_RECVMBOX_SIZE = 16`, `LWIP_ARP`, `LWIP_ETHERNET`, `LWIP_ICMP`, `LWIP_RAW`, `LWIP_IP4`, `LWIP_UDP`, `LWIP_TCP`, `LWIP_NETCONN`, `LWIP_SOCKET`, `LWIP_HTTPD`, and `LWIP_DHCP`.
  * **Memory & Routing Hook:** Sets `MEM_SIZE = 32 * 1024`, `PBUF_POOL_SIZE = 32`, `PBUF_POOL_BUFSIZE = 1536`, software checksum generation/checking (`CHECKSUM_* = 1`), `HTTPD_USE_CUSTOM_FSDATA = 1`, and `LWIP_HOOK_IP4_ROUTE_SRC(src, dest)` mapped to `net_port_route_src((src), (dest))`.

### Application & Driver Source Files
* **`u54_1.c`:** Entry function `u54_1()` clears CSRs, calls `PLIC_init()`, enables clocks/clears resets, initializes `APP_UART`, installs `freertos_risc_v_trap_handler` in `mtvec`, calls `low_level_init()` and `net_lwip_init()`, creates `PHY_MON` and `CLI_TASK`, and starts `vTaskStartScheduler()`. Also implements `vAssertCalled()`, `vApplicationMallocFailedHook()`, `freertos_risc_v_application_interrupt_handler()`, and `vApplicationStackOverflowHook()`.
* **`mac_hw.h` & `mac_hw.c`:** Defines `MAC_HW_PACKET_MAX` (`1518U`), `MAC_HW_TX_SLOT_SIZE` (`1536U`), `MAC_HW_TX_RING_SLOTS` (`8U`), `mac_hw_desc_t`, and `mac_hw_port_state_t` (with 16-byte aligned `rx_buf` and `tx_buf`). Provides `low_level_init()`, `mac_hw_prepare_mdio_controller()` (enabling `GEM_MAN_PORT_EN` on `g_mac1` / `g_mac0`), `mac_hw_enable_irqs()`, `mac_hw_get_link_status()`, `mac_hw_send_frame()`, and ISR callbacks `mac_hw_rx_isr_cb` / `mac_hw_tx_isr_cb`.
* **`net_tasks.h` & `net_tasks.c`:** Manages `s_ports[32]` (`net_port_t`), `RX_QUEUE_SIZE` (`16U`), and `DHCP_FALLBACK_SEC` (`10U`). Implements `net_lwip_init()`, `tcpip_init_done_cb()`, `eth_rx_task()`, `phy_monitor_task()`, `poll_port_link_and_dhcp()`, `net_port_trigger_dhcp()`, `net_port_send_arp()`, `net_port_send_ping()` (via `tcpip_callback()`), and `net_port_route_src()`.
* **`uart_cli.h` & `uart_cli.c`:** Implements `cli_task()`, `get_cli_line()`, `print_status()`, `print_single_port_status()`, `print_help()`, `parse_port_arg()`, ICMP ping helpers (`send_ping()`, `ping_recv_cb()`), and `my_iperf_report_cb()`.
* **`app_shared.h` & `app_shared.c`:** Defines `PRINT_STRING`, `g_debug_monitor`, `g_web_log_buf[2048]`, `g_led_state`, `log_msg()` (writing to UART and rolling `g_web_log_buf`), `set_led_state()`, and `toggle_led_state()`.
* **`web_dashboard.c`:** Implements custom lwIP httpd filesystem callbacks (`fs_open()`, `fs_close()`, `fs_read()`, `fs_bytes_left()`) and `handle_web_command()` to serve a live HTML status/log page in `g_html_buf[4096]` and handle `/led_toggle`, `/led_on`, and `/led_off` requests.

---

## 5. Problems Encountered & How We Fixed Them

1. **`GEM0` (Port J1 / `e1`) Stalling During Initialization:**
   * **Problem:** Initializing `GEM0` (`e1`) hung or failed when MDIO management (`GEM_MAN_PORT_EN`) was not enabled on the MDIO controller (`g_mac1`) or when GEM reset pulsing was missing.
   * **Fix:** Added GEM clock/reset handling in `board_init.c` and enabled `GEM_MAN_PORT_EN` on `g_mac1` (setting `mac_base` to `0x20112000UL` if needed) in `mac_hw_prepare_mdio_controller()` before `MSS_MAC_init()`.
2. **Linker Errors for `fs_open`, `fs_close`, and `fs_bytes_left` / Missing `fsdata_custom.c`:**
   * **Problem:** `httpd.c` referenced `fs_*` functions when stock `http/fs.c` was excluded (`LWIP_EXCLUDE_C`), or `fs.c` failed to compile because `HTTPD_USE_CUSTOM_FSDATA` (`1`) looked for `fsdata_custom.c`.
   * **Fix:** Provided custom `fs_open`, `fs_close`, `fs_read`, and `fs_bytes_left` callbacks in `web_dashboard.c` with `HTTPD_USE_CUSTOM_FSDATA = 1` in `lwipopts.h`, and updated `middleware/lwip.mk` so FreeRTOS-specific files (`sys_arch.c` and `ports/freertos/include`) are dynamically selected when `ENABLE_FREERTOS=1` while excluding stock `http/fs.c` when custom callbacks are used.
3. **Boot Reset / Reboot When Both Ethernet Cables Are Connected at Startup:**
   * **Problem:** Starting with both J1 and J2 cables plugged in caused immediate RX/interrupt activity right as `vTaskStartScheduler()` began, leading to resets/reboots before the system stabilized.
   * **Fix:** Deferred `mac_hw_enable_irqs(2U)` out of `u54_1()` into `phy_monitor_task()` after startup delays, and gave `ETH_RX_<i>` tasks a `4096U` stack at priority `tskIDLE_PRIORITY + 3` (below `tcpip_thread`).
4. **Interfaces Showing Static IP Immediately During DHCP Startup:**
   * **Problem:** Calling `apply_port_static_ip(p)` unconditionally during `tcpip_init_done_cb()` assigned the static IP before DHCP completed.
   * **Fix:** Kept interfaces at `0.0.0.0` at startup when `LWIP_DHCP` is enabled, applying static IPv4 only on DHCP timeout (`DHCP_FALLBACK_SEC = 10U`) or when `LWIP_DHCP` is disabled.
5. **Single-Port vs. Multi-Port DHCP Trigger & Same-Subnet Replies:**
   * **Problem:** Re-triggering DHCP needed to target an individual port (`dhcp [port]`), and dual ports on the same subnet (`192.168.20.x`) needed source-IP routing.
   * **Fix:** Parsed `[port]` in `cli_task()` and routed outbound IPv4 traffic by source IP via `LWIP_HOOK_IP4_ROUTE_SRC` -> `net_port_route_src()`.

---

## 6. Building, Loading & Testing

### Building (`ddr-release` Recommended)
The recommended build target is for **DDR** (such as `ddr-release`) because the memory footprint of FreeRTOS, lwIP, and the Ethernet DMA buffers requires more memory than fits comfortably in on-chip L2-LIM.

From your project directory with the RISC-V toolchain (`riscv-none-elf-gcc`) in your `PATH`:

```sh
# Icicle Kit (dual-port: e0 + e1)
make BOARD=mpfs-icicle-kit clean ddr-release

# Discovery Kit (single-port)
make BOARD=mpfs-disco-kit clean ddr-release
```

You can also toggle middleware components on the command line (for example, `ENABLE_FREERTOS=1 ENABLE_LWIP=1` or `ENABLE_FREERTOS=0 ENABLE_LWIP=1`).

### Loading via HSS (`tools/mpfs-terminal.py` / `netboot` / `ymodem`)
1. Connect the board USB-UART and open `tools/mpfs-terminal.py` on the HSS console (`/dev/ttyUSB0` or your system's HSS port):
   ```sh
   python3 tools/mpfs-terminal.py /dev/ttyUSB0 --kernel build/mpfs-icicle-kit/ddr-release/mpfs-freertos.elf
   ```
   *(Substitute `mpfs-disco-kit` in the build path when loading for the Discovery Kit, or load your generated `.bin` / HSS payload via `serialboot`, `netboot <server_ip> boot.bin`, or `ymodem spi` in HSS TinyCLI as used in your board flow.)*

### Expected Console Output & Testing (`eth-cli>`)
Open the application UART console (`115200` baud, 8N1) to observe bring-up and run interactive commands:

```text
=======================================================
 PolarFire SoC - FreeRTOS + lwIP Network Engine (U54_1)
=======================================================
[HW e0] Initializing GEM1 TBI/SGMII + VSC8662 (J2)...
[HW e0] Calling MSS_MAC_init (phy=32, pcs=16, addr=9, if=4)...
[HW e0] MSS_MAC_init returned.
[HW e0] DMA RX/TX descriptors armed.
[HW e1] Initializing GEM0 TBI/SGMII + VSC8662 (J1)...
[HW e1] Calling MSS_MAC_init (phy=32, pcs=16, addr=8, if=4)...
[HW e1] MSS_MAC_init returned.
[HW e1] DMA RX/TX descriptors armed.
[INIT] Starting FreeRTOS Kernel Scheduler on U54_1...
```

Once DHCP binds (or falls back after 10s), test from your host PC and `eth-cli>`:

```sh
# Check port status, link state, IPs, and packet counts in CLI
status

# Re-trigger DHCP on a single port (0 on Discovery Kit; 0 or 1 on Icicle Kit)
dhcp 0

# Ping the board IP from your Linux PC
ping -c 4 192.168.20.80

# Open HTTP dashboard on port 80 or run iPerf TCP test on port 5001
curl -i "http://192.168.20.80/led_toggle"
iperf3 -c 192.168.20.80 -p 5001
```

### Debugging with JTAG / OpenOCD / GDB
For JTAG debugging on PolarFire SoC (leaving E51/HSS intact while halting/inspecting U54 harts), start OpenOCD in one terminal and attach `riscv-none-elf-gdb` in a second terminal using your project's OpenOCD/GDB targets, while keeping the application UART terminal open to view `configASSERT`, stack overflow, or `pvPortMalloc` hook messages.


