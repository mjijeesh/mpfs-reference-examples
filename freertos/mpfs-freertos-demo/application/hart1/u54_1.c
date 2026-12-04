/**
 * @file u54_1.c
 * @brief Hart 1 (U54_1) entry point for PolarFire SoC FreeRTOS bring-up.
 */

#include <stdint.h>
#include "board_config.h"
#include "rtos_init.h"

/* Board-level peripheral clock, reset, UART/LED, and PLIC setup */
extern void board_periph_init(void);

/**
 * @brief Main entry point executed on PolarFire SoC hart U54_1.
 *
 * Clears any pending software interrupt, enables MSIP in mie, initializes
 * board peripherals, prints the bring-up banner, and hands control to FreeRTOS.
 */
void u54_1(void)
{
    /* Clear stale machine software interrupts and enable MSIP bit in mie */
    clear_soft_interrupt();
    set_csr(mie, MIP_MSIP);

    /* Bring up subsystem clocks, UART, LED GPIO, and PLIC */
    board_periph_init();

    /* Print startup banner over the configured application UART */
    MSS_UART_polled_tx_string(APP_UART,
                              (const uint8_t *)"\r\n========================================\r\n"
                                               " PolarFire SoC FreeRTOS  Demo \r\n"
                                               "========================================\r\n");

    /* Install FreeRTOS trap handler, create tasks, and start the scheduler */
    app_rtos_init_and_start();
}