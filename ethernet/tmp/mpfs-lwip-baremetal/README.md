# lwip Bare-Metal Ethernet Example on PolarFire SoC (Discovery Kit & Icicle Kit)

This  is a bare-metal RISC-V Ethernet reference application for the Microchip PolarFire SoC family. Built on the `mpfs_hal` hardware abstraction layer and a cooperative polling (`NO_SYS = 1`) lwIP TCP/IP stack, the **same codebase** supports both single-MAC boards (such as the **PolarFire SoC Discovery Kit**) and dual-MAC boards (such as the **PolarFire SoC Icicle Kit**), executing from either on-chip L2-LIM SRAM or external DDR4 memory.

Out of the box, the application provides DHCPv4 discovery with automatic static IPv4 fallback, a non-blocking serial CLI (`eth-cli>`), ICMP echo (`ping`), an embedded HTTP web server (TCP port 80) with LED control and a rolling command/UART log, and an in-memory TFTP server (UDP port 69).

---

## 1. Concepts & Terminology

Before diving into code, let's clarify a few terms in plain language:

* **Bare-Metal (`NO_SYS = 1`):** Running code directly on the processor without an Operating System (like Linux or FreeRTOS). Your main loop polls the network stack and serial console directly.
* **RTOS Mode (`NO_SYS = 0`):** When FreeRTOS is enabled in companion configurations, preemptive tasks (such as `tcpip_thread`, per-port RX worker tasks, monitor tasks, and CLI tasks) run using tick interrupts and synchronization primitives.
* **lwIP (Lightweight IP):** A small, open-source TCP/IP networking stack designed for embedded systems. In `NO_SYS = 1` mode, timers and protocol events are polled directly; in `NO_SYS = 0` mode, lwIP runs with `tcpip_thread` and `sys_arch`.
* **HSS (Hart Software Services):** The bootloader for PolarFire SoC. It runs on the monitor core (`E51`), initializes clocks and DDR4 memory, and loads/starts application cores (`U54`).
* **MAC (Media Access Control) & PHY (Physical Layer):** The MAC (inside the PolarFire SoC chip, named `GEM0` or `GEM1`) handles digital Ethernet frames and DMA descriptors. The PHY (an external chip on the board) translates those digital signals into electrical signals for the RJ45 Ethernet cable.
* **MDIO (Management Data Input/Output):** A two-wire control bus used by software to read and write PHY and PCS registers (link status, speed, duplex, auto-negotiation).
* **PLIC & CLINT:** On PolarFire SoC, PLIC routes external hardware interrupts (including MAC interrupts) to the hart, while CLINT provides `mtime` (`1 MHz`) and `mtimecmp` for timing.
* **Single-MAC vs. Dual-MAC:** A single-MAC setup (such as the Discovery Kit) brings up one Ethernet interface (`e0`), while a dual-MAC setup (such as the Icicle Kit) can bring up two Ethernet interfaces (`e0` and `e1`).

---


## 2. Ethernet PHY & MAC Bring-Up Settings

Whether you are running on a **Discovery Kit** (single MAC) or an **Icicle Kit** (single or dual MAC), the application follows the same clean, single-threaded bring-up and polling flow.

### A. Clocks and Resets (`boards/mpfs-icicle-kit/board_init.c`)
Before we can use the Ethernet ports, we must turn on their power/clocks and bring them out of reset. We do this simultaneously for both MACs:
```c
mss_config_clk_rst(MSS_PERIPH_MAC0, (uint8_t)MPFS_HAL_FIRST_HART, PERIPHERAL_ON);
mss_config_clk_rst(MSS_PERIPH_MAC1, (uint8_t)MPFS_HAL_FIRST_HART, PERIPHERAL_ON);
```

### B. Board Configuration (`boards/mpfs-icicle-kit/board_config.h`)
We define a list called `NET_PORT_LIST`. We place GEM1 (Port J2) first in this list so it gets initialized first. We also tell GEM0 to use GEM1's MDIO controller:
```c
// Inside the configuration for GEM0 (Port J1):
.mac_dev  = &g_mac0,  // Use GEM0 for data
.mdio_mac = &g_mac1,  // Borrow GEM1 for PHY configuration!
.phy_addr = 8U,       // Channel 0
```

### C. Ring Buffers (`mss_ethernet_mac_sw_cfg.h`)
The Ethernet hardware uses DMA (Direct Memory Access) to move packets into memory without bothering the CPU. DMA requires "Ring Buffers". 
*Note: The PolarFire SoC requires at least 16 descriptors per ring to function correctly. Anything less will cause packets to drop silently!*
```c
#define MSS_MAC_RX_RING_SIZE (32U) 
#define MSS_MAC_TX_RING_SIZE (16U)
```

---

### A. Initialization Order (`u54_1.c`)

Bringing hardware and software up in the right order prevents premature interrupts, uninitialized memory access, and hangs:

1. **Board Peripherals & Console UART (`board_init.c`, `u54_1.c`):** Turn on peripheral clocks/resets (`mss_config_clk_rst(..., PERIPHERAL_ON)`), run `board_periph_init()`, and initialize `APP_UART` at `115200` baud (8N1).
2. **MAC & PHY Hardware (`mac_hw.c`):** Walk through the configured port table (`NET_PORT_LIST` or single-port `APP_*` fallback), enable MDIO management (`GEM_MAN_PORT_EN`), configure each MAC/PHY instance, and prime the 16-byte aligned RX DMA ring descriptors.
3. **lwIP Stack & Interfaces (`net_task.c`):** Initialize lwIP (`lwip_init()`), register a `struct netif` for each configured port, start DHCP when link is up (or wait for link-up in the poll loop), and keep static fallback IPv4 settings ready (`0.0.0.0` until DHCP binds or times out).
4. **Application Servers & CLI (`u54_1.c`, `uart_task.c`):** Start the HTTP server (TCP/80) and TFTP server (UDP/69), and print the CLI help banner.
5. **Enable Interrupts Last (`u54_1.c`):** Enable MAC PLIC interrupts and RISC-V machine external/global interrupts (`MIP_MEIP`, `MSTATUS_MIE`) only after hardware, DMA queues, and lwIP are ready.

### B. Cooperative Superloop (`u54_1.c`, `net_task.c`, `uart_task.c`)



Because `NO_SYS = 1` runs without an RTOS scheduler, the main `while (1)` loop in `u54_1.c` keeps everything moving smoothly:

* **RX Callback (`on_mac_rx_frame`):** When a packet arrives, the MAC hardware triggers a callback that copies the raw frame into a per-port ring buffer (`rx_raw_queue`) and returns quickly without doing heavy protocol work inside the interrupt handler.
* **`net_lwip_poll()`:** Advances lwIP software timers (`sys_check_timeouts()`), drains queued RX frames into `netif->input()`, detects PHY link-up/link-down changes, manages DHCP lease completion vs. `DHCP_FALLBACK_MS` static IP fallback, and handles outbound `ping` replies.
* **`uart_task_poll()`:** Reads serial characters non-blockingly and supports `help` / `?`, `status`, `dhcp [port]`, `ping <ip> [port]`, `tftp`, and `reset`.

### C. Board Configuration (`board_config.h` & `board_init.c`)

Each board target supplies its port table (`NET_PORT_LIST`), MAC addresses, fallback static IPv4 settings, PHY parameters, and clock/reset setup in `board_config.h` and `board_init.c`:

* On a **single-MAC** setup (such as the Discovery Kit), `NET_PORT_LIST` defines one port (`e0`)—or falls back to the single-port `APP_*` macros—using that board's MAC, PHY address, and MDIO bus.
* On a **dual-MAC** setup (such as the Icicle Kit), `NET_PORT_LIST` defines two ports (`e0` and `e1`) with their respective MAC/PHY settings.

---

## 3. Additional Details for Dual-MAC on the Icicle Kit

When enabling **both** Ethernet ports on the **PolarFire SoC Icicle Kit** (Port J2 and Port J1), extra hardware and networking details come into play beyond the basic single-port flow.

### A. Hardware Mapping & The Shared MDIO(`GEM1` Drives MDIO for Both Ports)

On the Icicle Kit, Port J2 (`GEM1`) and Port J1 (`GEM0`) connect to a dual-port VSC8662 PHY, **but the MDIO management bus is wired to `GEM1` (Port J2)**:

| Feature | Icicle Kit — Port 0: `e0` (Port J2 / `GEM1`) | Icicle Kit — Port 1: `e1` (Port J1 / `GEM0`) | Discovery Kit — Single Port |
| :--- | :--- | :--- | :--- |
| **Port Count** | Dual-port (`e0` and `e1`) | Dual-port (`e0` and `e1`) | Single-port (`e0`) |
| **MAC & PHY Setup** | `g_mac1` (`0x20112000UL`) with VSC8662 (`phy_addr = 9`, `pcs_phy_addr = 16`) | `g_mac0` (`0x20110000UL`) with VSC8662 (`phy_addr = 8`, `pcs_phy_addr = 16`) | Single-port board descriptor or `APP_*` fallback |
| **MDIO Management Bus** | Native (`g_mac1`) | **Shared via `g_mac1` (`.mdio_mac = &g_mac1`)** | Native MAC MDIO (unless board descriptor specifies another MDIO MAC) |
| **Default Interface Role** | Registered first (`netif_default` on port 0) | Secondary port (`e1`) | Single active interface (port 0 / `netif_default`) |

What this means in practice:

* **Initialize `GEM1` (J2) before `GEM0` (J1):** Place `GEM1` first in `NET_PORT_LIST` so its MDIO bus is initialized and ready before `GEM0` tries to access its PHY.
* **Keep both MAC clocks/resets enabled:** In `board_init.c`, ensure both `MSS_PERIPH_MAC1` and `MSS_PERIPH_MAC0` have clocks enabled and resets released (`PERIPHERAL_ON`).
* **Enable MDIO port control:** In `mac_hw.c`, `mac_hw_prepare_mdio_controller()` ensures `GEM_MAN_PORT_EN` is set on the MDIO-owning MAC controller (setting `mac_base` to `0x20112000UL` for `g_mac1` or `0x20110000UL` for `g_mac0` if not yet populated).

### B. Source-Based IPv4 Routing When Both Ports Share a Subnet

If both J2 and J1 are plugged into the same network or switch, both interfaces can receive IP addresses on the same subnet (for example, `192.168.20.x`).

Without source routing, lwIP may choose an outgoing interface based only on the destination address rather than matching the packet's source IP—meaning a reply to a packet that arrived on one port could be sent out the other port. In `lwipopts.h`, `LWIP_HOOK_IP4_ROUTE_SRC` calls `net_port_route_src()` so replies exit the interface that owns the source IPv4 address.

### C. Link-Gated DHCP & Boot Timing on Secondary Ports

At boot, one port's link or DHCP exchange may finish sooner than the other's:

* Starting DHCP only once `link_up` is true—and using a generous `DHCP_FALLBACK_MS` timeout window (such as `20000` ms)—avoids cutting off a port that is still finishing link negotiation or waiting on a DHCP server response right after startup.
* You can also re-run DHCP on a specific port at runtime from the CLI using `dhcp 0` or `dhcp 1` (and check per-port link, IP, and packet counts with `status`).

---

## 4. Build System, Middleware & Source Layout

* **Build System (`middleware/*.mk`):** `middleware/middleware.mk`, `middleware/freertos.mk`, and `middleware/lwip.mk` assemble middleware include paths, C sources, and assembly files based on `ENABLE_FREERTOS` and `ENABLE_LWIP`, and filter out `LWIP_EXCLUDE_C` (such as stock `http/fs.c` when custom `fs_*` callbacks are used).
* **Core Bare-Metal Modules:**
  * `u54_1.c`: Application entry point on `U54_1` (`hart1`), peripheral/UART setup, ordered init sequence, superloop (`net_lwip_poll()` and `uart_task_poll()`), and `hart1_soft_restart()`.
  * `mac_hw.h` & `mac_hw.c`: Hardware MAC/MDIO/PHY configuration, 16-byte aligned RX/TX DMA ring buffers, IRQ enable/disable helpers, and RX/TX callbacks.
  * `net_task.h` & `net_task.c`: lwIP `NO_SYS=1` integration, per-port `netif` and RX queue management, link-gated DHCP and static fallback, source-IP routing (`net_port_route_src()`), and raw ICMP `ping`.
  * `uart_task.h` & `uart_task.c`: Console UART output, `help` menu, line-buffered non-blocking CLI (`status`, `dhcp [port]`, `ping <ip> [port]`, `tftp`, `reset`).
  * `gpio_task.h` & `gpio_task.c`: Board LED state/control (`set_led_state()`, `toggle_led_state()`, `g_led_state`) and rolling log buffer (`log_msg()`, `g_web_log_buf`).
  * `fsdata_custom.c` / HTTP dashboard: Serves status/control pages over HTTP (port 80) and handles LED toggle/on/off actions.

---



## 5. lwIP Networking Configuration (`lwipopts.h`)

The bare-metal configuration sets `NO_SYS = 1` (cooperative superloop, no RTOS threads):

* **Memory pools & heap:** Sized for DDR builds (`MEM_SIZE = 128 * 1024`, `PBUF_POOL_SIZE = 32`, `MEMP_NUM_TCP_PCB = 16`, `MEMP_NUM_UDP_PCB = 8`) with a smaller footprint option when `MEM_TARGET_LIM` is defined for L2-LIM SRAM.
* **Protocols & services:** Enables ARP, Ethernet, ICMP, RAW (used by CLI `ping`), DHCP, UDP (DHCP/TFTP), TCP (HTTP), and built-in HTTP/TFTP applications.
* **Source routing hook:** Defines `LWIP_HOOK_IP4_ROUTE_SRC(src, dest)` to route replies through the interface matching `src`.

---

## 6. Building the Project

You need a Linux environment with the RISC-V GNU Toolchain (`riscv-none-elf-gcc`) installed.

1. **Open a terminal** and navigate to your project directory:

   ```sh
   cd ~/git/mpfs-reference-examples/mpfs-lwip-baremetal
   ```

2. **Build the application** for your target board and memory configuration (for example, `mpfs-icicle-kit` DDR release):

   ```sh
   make BOARD=mpfs-icicle-kit clean ddr-release
   ```

   *(For a single-MAC Discovery Kit build, pass the Discovery Kit board target name to `BOARD=...`.)*

   ```text
   [CC]  platform/mpfs_hal/common/nwc/mss_pll.c
   [CC]  platform/mpfs_hal/common/nwc/mss_sgmii.c
   [CC]  platform/mpfs_hal/startup_gcc/newlib_stubs.c
   [CC]  platform/mpfs_hal/startup_gcc/system_startup.c
   [AS]  platform/hal/hw_reg_access.S
   [AS]  platform/mpfs_hal/startup_gcc/mss_entry.S
   [AS]  platform/mpfs_hal/startup_gcc/mss_utils.S
   [LD]  build/mpfs-disco-kit/ddr-release/mpfs-net-app.elf
   [HSS] Generating boot payload: build/mpfs-disco-kit/ddr-release/mpfs-net-app_payload.bin
   Hart Software Service formatted boot image generator v0.99.53
   Copyright (c) 2021-2026 Microchip FPGA Embedded Systems Solutions.Set-name is >>PolarFire-SoC-HSS::mpfs-net-app<<
   Output filename is >>build/mpfs-disco-kit/ddr-release/mpfs-net-app-payload.bin<<   
   text       data        bss        dec        hex    filename
   80272       3728    1410208    1494208     16ccc0    
   build/mpfs-disco-kit/ddr-release/mpfs-net-app.elf
   ```

  


## 7. Loading the Application onto the Board

You can load your compiled binary onto the board using the pre-installed HSS bootloader in two ways:

### Option A: Loading via HSS SerialBoot (Over USB) - 
This sends the file over the USB cable. 
1. Ensure the Icicle Kit's Micro-USB is connected to your PC.
2. In a Linux terminal, run the provided Python script to trigger the upload to the HSS serial port (usually `/dev/ttyUSB0`):
   ```
   python3 tools/mpfs-terminal.py /dev/ttyUSB0 --kernel build/mpfs-icicle-kit/ddr-release/mpfs-net-app-dualport-payload.bin 
   ```
   *The script will say "Uploading...", write the file into the board's RAM, and command the board to boot.*

   
Reset the board and press any key inside mpfs-terminal.py to enter the `HSS >>` prompt.

Execute serialboot. HSS emits the SFL magic trigger, mpfs-terminal.py automatically replies with the handshake ACK and transfers the payload with CRC16 verification, and HSS parses the payload chunks and boots `U54_1`.


* Expected Terminal Output:

      ```
      [MPFS-TERM] Opened /dev/ttyUSB1 at 115200 baud. (Press Ctrl+C to exit)
      [MPFS-TERM] Type 'serialboot' on prompt to trigger download.

      >> serialboot

      [SERIALBOOT] Staging buffer @ 0x0080000000. Waiting for SFL host...
      sL5DdSMmkekro[MPFS-TERM] Magic trigger matched! Replying with handshake ACK...
      [MPFS-TERM] Uploading build/mpfs-disco-kit/ddr-release/mpfs-net-app_payload.bin (85936 bytes) -> 0x80000000...
      |====================| 100.0% (85936/85936 B)
      [MPFS-TERM] Transfer Complete (7.7 KB/s).
      [MPFS-TERM] Sending JUMP Command to boot application...
      [MPFS-TERM] Terminal active. Continuing console output...
      [SERIALBOOT] Transfer complete (85936 bytes received, host base: 0x80000000).
      [PAYLOAD] Detected HSS Boot Image header (magic: 0xb007c0de).
      [PAYLOAD] Set Name : "PolarFire-SoC-HSS::mpfs-net-app"
      [PAYLOAD] Image Len: 85936 bytes
      [PAYLOAD]   Chunk[0]: Hart=1  Load=0x0000000790  Exec=0x0080000000  Size=80272 bytes
      [PAYLOAD]   Chunk[1]: Hart=1  Load=0x0000014120  Exec=0x0080013990  Size=32 bytes
      [PAYLOAD]   Chunk[2]: Hart=1  Load=0x0000014140  Exec=0x00800139b0  Size=3696 bytes
      [PAYLOAD] Registering boot image and dispatching U54 harts...
      [368.609040] boot_service(u54_1):: BOOT_FLAG_SKIP_OPENSBI found
      [368.668524] boot_service(u54_1) :: [SetupPMP] -> [SetupPMPComplete]
      [368.701369] u54 State Change:  [Booting] [Booting] [Booting] [Booting]
      [368.710917] boot_service(u54_1) :: [SetupPMPComplete] -> [ZeroInit]
      [368.757311] boot_service(u54_1) :: [ZeroInit] -> [Download]
      [368.787101] boot_service(u54_1)::Processing boot image: "mpfs-net-app"
      [368.852878] u54 State Change:  [Booting] [Running] [Running] [Running]
      ```

*Optional: To store the payload in onboard SPI Flash, pass \--flash \--kernel-adr 0x00020000 to mpfs-terminal.py.*



### Option B: Loading via HSS  Netboot (Over Network)
This is much faster but requires a TFTP server on your Linux PC.
1. Copy `mpfs-net-app-dualport_payload.bin` to your PC's TFTP folder and rename it to `boot.bin`.
2. Open a standard serial terminal to the HSS console:
   ```bash
     minicom -b 115200  -D /dev/ttyUSB0      
   ```

   Or if using the `mpfs-term.py`  terminal application

   ```
   python3 tools/mpfs-terminal.py /dev/ttyUSB0  

   ```
3. Press a key on your keyboard to stop the default boot process and enter the `TinyCLI` prompt.

4. Tell the board to download the file from your PC's IP address (e.g., `192.168.20.94`):
   ```text
   >> netboot 192.168.20.94 boot.bin
   ```

---

### Option C: Loading via HSS  YMODEM 
This is much faster but requires a Serial Terminal with YMDOEM support like TeraTermPro on windows or minicom on linux.
1. Copy `mpfs-net-app-dualport_payload.bin` to your PC's TFTP folder and rename it to `boot.bin`.
2. Open a standard serial terminal ( Teraterm Pro ) to the HSS console:
   
3. Press a key on your keyboard to stop the default boot process and enter the `TinyCLI` prompt.

4. Tell the board to download the file from your PC's using YMODEM
   ```text
   >> ymodem spi 
   ```
 You should get a message like below

     ```
      >> ymodem spi 
      [YMODEM] Ready to receive payload into 0x80000000 and flash at SPI offset 0x400...
      CCCCCCC 
    ```


  Now on the Teraterm `File->Transfer->YMODEM->Send`

  Select the paylod file from build/mpfs-icicle-kit/ddr-release/mpfs-netapp-dualport-payload.bin

  Transfer will take  less than a  minute  to downlaod the file to the DDR memory.

  Once the transfer is finished, we should see the below message 


 ``` 
>> ymodem spi

[YMODEM] Ready to receive payload into 0x80000000 and flash at SPI offset 0x400...
CCCCCCCCC

Received 85936 bytes from mpfs-net-app-payload.bin (CRC32 is 0x0638C289)
[SPI-FLASH] Detected Microchip SST25WF (MFR: 0x62, DEV: 0x0613)
[SPI-FLASH] Backing up 1024 prefix bytes at 0x0...
[SPI-FLASH] Erasing 64 KiB sectors covering 0x400 (85936 bytes)...
[SPI-FLASH] Programming 85936 bytes to 0x400...
[SPI-FLASH] SUCCESS: Payload verified in SPI Flash @ 0x400! 
Reset board to boot.
```

_payload.bin` to your PC's TFTP folder and rename it to `boot.bin`.
2. Open a standard serial terminal ( Teraterm Pro ) to the HSS console:
   
3. Press a key on your keyboard to stop the default boot process and enter the `TinyCLI` prompt.

4. Tell the board to download the file from your PC's using YMODEM
```text
   >> ymodem spi 
 ```
 You should get a message liek 

* Expected Terminal Output:

      ```
      [MPFS-TERM] Opened /dev/ttyUSB1 at 115200 baud. (Press Ctrl+C to exit)
      [MPFS-TERM] Type 'serialboot' on prompt to trigger download.

      >> serialboot

      [SERIALBOOT] Staging buffer @ 0x0080000000. Waiting for SFL host...
      sL5DdSMmkekro[MPFS-TERM] Magic trigger matched! Replying with handshake ACK...
      [MPFS-TERM] Uploading build/mpfs-disco-kit/ddr-release/mpfs-net-app_payload.bin (85936 bytes) -> 0x80000000...
      |====================| 100.0% (85936/85936 B)
      [MPFS-TERM] Transfer Complete (7.7 KB/s).
      [MPFS-TERM] Sending JUMP Command to boot application...
      [MPFS-TERM] Terminal active. Continuing console output...
      [SERIALBOOT] Transfer complete (85936 bytes received, host base: 0x80000000).
      [PAYLOAD] Detected HSS Boot Image header (magic: 0xb007c0de).
      [PAYLOAD] Set Name : "PolarFire-SoC-HSS::mpfs-net-app"
      [PAYLOAD] Image Len: 85936 bytes
      [PAYLOAD]   Chunk[0]: Hart=1  Load=0x0000000790  Exec=0x0080000000  Size=80272 bytes
      [PAYLOAD]   Chunk[1]: Hart=1  Load=0x0000014120  Exec=0x0080013990  Size=32 bytes
      [PAYLOAD]   Chunk[2]: Hart=1  Load=0x0000014140  Exec=0x00800139b0  Size=3696 bytes
      [PAYLOAD] Registering boot image and dispatching U54 harts...
      [368.609040] boot_service(u54_1):: BOOT_FLAG_SKIP_OPENSBI found
      [368.668524] boot_service(u54_1) :: [SetupPMP] -> [SetupPMPComplete]
      [368.701369] u54 State Change:  [Booting] [Booting] [Booting] [Booting]
      [368.710917] boot_service(u54_1) :: [SetupPMPComplete] -> [ZeroInit]
      [368.757311] boot_service(u54_1) :: [ZeroInit] -> [Download]
      [368.787101] boot_service(u54_1)::Processing boot image: "mpfs-net-app"
      [368.852878] u54 State Change:  [Booting] [Running] [Running] [Running]
      ```

*Optional: To store the payload in onboard SPI Flash, pass \--flash \--kernel-adr 0x00020000 to mpfs-terminal.py.*



## 9. Expected Outputs & Testing

Open a serial terminal on the **Application Console** UART (`115200` baud, 8N1, such as `/dev/ttyUSB1` or `/dev/ttyUSB2` depending on your board/USB hub mapping).

**Expected Boot & Link/DHCP Output:**

```text
========================================================
 PolarFire SoC Icicle Kit - Bare-Metal lwIP NetApp
 Entry @ 0x0080001cd0 | Boot T+15660 ms | Type 'help' for CLI
========================================================
[HW e0] Initializing GEM1 TBI/SGMII + VSC8662 (J2)...
[MAC e0] GEM1 TBI/SGMII + VSC8662 (J2) ready (RX ring=32, avail_rx=0, avail_tx=1001)
[HW e1] Initializing GEM0 TBI/SGMII + VSC8662 (J1)...
[MAC e1] GEM0 TBI/SGMII + VSC8662 (J1) ready (RX ring=32, avail_rx=0, avail_tx=1001)
[DHCP e0] Link DOWN at init -> waiting for link-up before starting DHCP...
[DHCP e1] Link UP at init -> started DHCP discovery (20000 ms timeout)...

[NET e0 @ T+23528 ms] GEM1 TBI/SGMII + VSC8662 (J2)
[NET e0] Link : DOWN (N/A, N/A)
[NET e0] MAC  : 00:04:a3:11:22:34
[NET e0] IP   : 0.0.0.0 | Mask: 0.0.0.0 | GW: 0.0.0.0
[NET e0] Pkts : RX=0  TX=0

[NET e1 @ T+23545 ms] GEM0 TBI/SGMII + VSC8662 (J1)
[NET e1] Link : UP (1000 Mbps, Full-Duplex)
[NET e1] MAC  : 00:04:a3:11:22:33
[NET e1] IP   : 0.0.0.0 | Mask: 0.0.0.0 | GW: 0.0.0.0
[NET e1] Pkts : RX=0  TX=0
[INIT] Starting HTTP (TCP/80) & TFTP (UDP/69) @ T+23564 ms...

========================================================================
 PolarFire SoC Bare-Metal Network CLI
========================================================================
  help / ?                     - Show this command reference
  status                       - Show link, MAC, IPv4, and RX/TX counts
  dhcp [port]                  - Restart DHCP on [port] (default: 0)
  ping <ip> [port]             - Send 32B ICMP Echo Request (default port: 0)
  tftp                         - Print TFTP RAM-disk info
------------------------------------------------------------------------
  Active Services: HTTP Server (TCP/80) | TFTP Server (UDP/69)
========================================================================
[APP] Initialization complete. Entering main poll loop.
eth-cli> [DHCP e1] Lease acquired!

[NET e1 @ T+31316 ms] GEM0 TBI/SGMII + VSC8662 (J1)
[NET e1] Link : UP (1000 Mbps, Full-Duplex)
[NET e1] MAC  : 00:04:a3:11:22:33
[NET e1] IP   : 192.168.20.81 | Mask: 255.255.255.128 | GW: 192.168.20.1
[NET e1] Pkts : RX=28  TX=7

eth-cli> status

[NET e0 @ T+45960 ms] GEM1 TBI/SGMII + VSC8662 (J2)
[NET e0] Link : DOWN (N/A, N/A)
[NET e0] MAC  : 00:04:a3:11:22:34
[NET e0] IP   : 0.0.0.0 | Mask: 0.0.0.0 | GW: 0.0.0.0
[NET e0] Pkts : RX=0  TX=0

[NET e1 @ T+45977 ms] GEM0 TBI/SGMII + VSC8662 (J1)
[NET e1] Link : UP (1000 Mbps, Full-Duplex)
[NET e1] MAC  : 00:04:a3:11:22:33
[NET e1] IP   : 192.168.20.81 | Mask: 255.255.255.128 | GW: 192.168.20.1
[NET e1] Pkts : RX=261  TX=156
eth-cli> 

[HTTP-CGI] cmd = led_toggle
[HTTP-CGI] cmd = led_toggle
[HTTP-CGI] cmd = led_toggle
[HTTP-CGI] cmd = led_toggle

```

*(On a dual-MAC Icicle Kit setup with both ports active, you will see status and DHCP/fallback messages for both `e0` and `e1`.)*

### Interactive CLI (`eth-cli>`)

Type `help` or `?` in the application serial console to list available commands:

* `help` / `?` — Show command help
* `status` — Show link state, speed/duplex, MAC address, IPv4 info, and RX/TX packet counts
* `dhcp [port]` — Restart DHCP on `[port]` (default `0`)
* `ping <ip> [port]` — Send a 32-byte ICMP Echo Request to `<ip>` via `[port]` (default `0`)
* `tftp` — Show TFTP server/RAM-disk information

### Network Tests from a Host PC (Using the Board's IPv4 Address)

**A. Ping Test (ICMP):**

```sh
ping -c 4 <board-ip>
```

**B. HTTP Web Server & LED Control (TCP Port 80):**

Open `http://<board-ip>/` in a browser or test via `curl`:

```sh
curl -i "http://<board-ip>/led_toggle"
```

**C. TFTP File Transfer (UDP Port 69):**

```sh
tftp -m octet <board-ip> -c put Makefile
tftp -m octet <board-ip> -c get Makefile /tmp/Makefile.rx
diff -s Makefile /tmp/Makefile.rx
```

---

## 10. Debugging on DDR (`ddr-debug`) — HSS-Assisted JTAG

Use ddr-debug when debugging with the full 128 MiB DDR4 memory map, large MAC rings (32 RX / 1001 TX descriptors), and the 1 MiB TFTP RAM-disk.  
**Critical Prerequisite:** DDR4 memory (0x80000000) is uninitialized immediately after power-on. Pre-flashed **Hart Software Services (HSS)** must run on E51 first to initialize PLLs and train the DDR4 controller. Accordingly, debug-ddr uses a **soft halt** (monitor halt, never reset halt) and only redirects **threads 2–5 (U54\_1–U54\_4)** to \_start, leaving **thread 1 (E51)** safely parked inside HSS.



 1. **Terminal 1 — Start the OpenOCD JTAG Server:** make BOARD=mpfs-icicle-kit openocd  
 2. **Terminal 2 — Open the Application Serial Console (MMUART4):** minicom \-b 115200 \-D /dev/ttyUSB2  
 3. **Terminal 3 — Build, Load into DDR & Run GDB:** make BOARD=mpfs-icicle-kit debug-lim

 
**Terminal 1: OpenOCD**

```sh
make BOARD=mpfs-icicle-kit openocd
```

```
xPack OpenOCD (Microchip SoftConsole build), x86_64 Open On-Chip Debugger
Info : only one transport option; autoselect 'jtag'
Info : Hardware thread awareness created
Info : Listening on port 6666 for tcl connections
Info : Listening on port 4444 for telnet connections
Info : clock speed 6000 kHz
Info : JTAG tap: mpfs.cpu tap/device found: 0x0f8181cf
Info : Examined RISC-V core; found 5 harts
Info : Listening on port 3333 for gdb connections
```

**Terminal 2: GDB Launch**

```sh
make BOARD=mpfs-disco-kit debug-ddr
```

```
GNU gdb (xPack GNU RISC-V Embedded GCC x86_64) 16.3
Reading symbols from build/mpfs-icicle-kit/ddr-debug/mpfs-net-app-dualport.elf...
Remote debugging using localhost:3333
0x0000000080002fb0 in ?? ()
Loading section .text_init, size 0xee0 lma 0x8000000
Loading section .text, size 0x183e0 lma 0x8000ee0
Loading section .ram_code, size 0x50 lma 0x80192c0
Loading section .sdata, size 0x30 lma 0x8019310
Loading section .data, size 0xf40 lma 0x8019340
Start address 0x0000000008000000, load size 107136
Transfer rate: 17 KB/sec, 9739 bytes/write.

Thread 5 (Thread 5 (Name: mpfs.hart4_u54_4, state: debug-request)):
Thread 4 (Thread 4 (Name: mpfs.hart3_u54_3, state: debug-request)):
Thread 3 (Thread 3 (Name: mpfs.hart2_u54_2, state: debug-request)):
Thread 2 (Thread 2 (Name: mpfs.hart1_u54_1, state: debug-request)):
Thread 1 (Thread 1 (Name: mpfs.hart0_e51, state: debug-request)):
Continuing.
```


### **C. Application Execution Output (App UART)**

**Command:** Open a serial viewer on the App UART (e.g., minicom \-D /dev/ttyUSB2 \-b 115200\) before you trigger the boot.  
**Purpose:** Monitors the U54 application logs, DHCP state machine, and provides an interactive CLI.  
**Expected Terminal Output:**

```text
========================================================
 PolarFire SoC Icicle Kit - Bare-Metal lwIP NetApp
========================================================
[INIT 1/7] SYSREG CLOCK_CR=0xffffffff  SOFT_RESET_CR=0x00000000
[MAC e0] GEM1 TBI/SGMII + VSC8662 (J2) ready
[DHCP e0] Started DHCP discovery...
[MAC e1] GEM0 TBI/SGMII + VSC8662 (J1) ready
[DHCP e1] Started DHCP discovery...
[APP] Initialization complete. Entering main poll loop.
```

**Plug Ethernet cables into J1 and J2.** You will see:
```text
[PHY e0] Link UP -> 1000 Mbps Full-Duplex
[PHY e1] Link UP -> 1000 Mbps Full-Duplex
[DHCP e0] Lease acquired!
[NET e0] IP   : 192.168.20.155 | Mask: 255.255.255.0
[DHCP e1] Lease acquired!
[NET e1] IP   : 192.168.20.156 | Mask: 255.255.255.0
```
