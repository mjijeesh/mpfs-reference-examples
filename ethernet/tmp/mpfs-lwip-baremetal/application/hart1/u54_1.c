/* u54_1.c */
#include <stdio.h>
#include <stdint.h>
#include "board_config.h"
#include "mac_hw.h"
#include "net_task.h"
#include "uart_task.h"
#include "web_server.h"
#include "tftp_server_app.h"

/* RISC-V CLINT mtime register address (1 MHz tick base on PolarFire SoC) */
#define CLINT_MTIME_ADDR    0x0200BFF8UL

/* Board-level peripheral bring-up routine */
extern void board_periph_init(void);

/**
 * @brief Returns elapsed system time in milliseconds from CLINT `mtime`.
 */
static uint32_t uptime_ms(void)
{
    uint64_t ticks = *(volatile uint64_t *)CLINT_MTIME_ADDR;
    return (uint32_t)(ticks / 1000ULL);
}

/**
 * @brief Bare-metal (`NO_SYS=1`) application entry point on PolarFire SoC U54_1 (hart1).
 */
void u54_1(void)
{
    char msg[256];

    clear_soft_interrupt();
    set_csr(mie, MIP_MSIP);

    board_periph_init();

    MSS_UART_init(APP_UART,
                  MSS_UART_115200_BAUD,
                  MSS_UART_DATA_8_BITS | MSS_UART_NO_PARITY | MSS_UART_ONE_STOP_BIT);

    snprintf(msg, sizeof(msg),
             "\r\n========================================================\r\n"
             " %s - Bare-Metal lwIP NetApp\r\n"
             " Entry @ 0x%010lx | Boot T+%u ms | Type 'help' for CLI\r\n"
             "========================================================\r\n",
             APP_BOARD_NAME,
             (unsigned long)(uintptr_t)&u54_1,
             (unsigned int)uptime_ms());
    uart_task_puts(msg);

    /* 1. Hardware layer: MAC, PHY/MDIO, and RX DMA rings */
    mac_hw_init();

    /* 2. lwIP stack, netifs, and DHCP/static IP configuration */
    net_lwip_init();

    /* 3. Application services (HTTP & TFTP) and CLI reference */
    snprintf(msg, sizeof(msg), "[INIT] Starting HTTP (TCP/80) & TFTP (UDP/69) @ T+%u ms...\r\n",
             (unsigned int)uptime_ms());
    uart_task_puts(msg);

    web_server_init();
    tftp_server_app_init();
    uart_task_print_help();

    /* 4. Enable MAC PLIC IRQs and hart external interrupts last */
    mac_hw_enable_irqs(2U);
    PLIC_SetPriority_Threshold(0U);
    set_csr(mie, MIP_MEIP);
    set_csr(mstatus, MSTATUS_MIE);

    uart_task_puts("[APP] Initialization complete. Entering main poll loop.\r\n");

    while (1) {
        net_lwip_poll();
        uart_task_poll();
    }
}

/**
 * @brief Disables `U54_1` interrupts and re-enters `u54_1()` without rebooting the bootloader.
 */
void hart1_soft_restart(void)
{
    uart_task_puts("\r\n[RESTART] Restarting U54_1 application without rebooting bootloader...\r\n");

    /* Disable global machine interrupts and external/software interrupt enables on U54_1 */
    clear_csr(mstatus, MSTATUS_MIE);
    clear_csr(mie, MIP_MEIP | MIP_MSIP | MIP_MTIP);
    clear_csr(mip, MIP_MEIP | MIP_MSIP);
    clear_soft_interrupt();

    /* Jump back to u54_1() entry point (skips bootloader and system startup) */
    u54_1();
}