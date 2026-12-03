/* u54_1.c */
#include <stdint.h>

#include "mpfs_hal/mss_hal.h"
#include "mpfs_hal/common/nwc/mss_nwc_init.h"
#include "drivers/mss/mss_mmuart/mss_uart.h"

#include "FreeRTOS.h"
#include "task.h"

#include "board_config.h"
#include "app_shared.h"
#include "mac_hw.h"
#include "net_tasks.h"
#include "uart_cli.h"

/**
 * @brief Application entry point executed on PolarFire SoC hart U54_1.
 *
 * Clears CSRs, initializes PLIC and system clocks, brings up UART and the FreeRTOS trap
 * handler, initializes MAC hardware (`low_level_init`) and lwIP/RX tasks (`net_lwip_init`),
 * enables MAC PLIC interrupts, creates monitor/CLI tasks, and starts the scheduler.
 */
void u54_1(void)
{
    write_csr(mscratch, 0);
    write_csr(mcause, 0);
    write_csr(mepc, 0);
    PLIC_init();

    /* Release peripheral soft resets and enable all subsystem clocks */
    SYSREG->SOFT_RESET_CR = 0U;
    SYSREG->SUBBLK_CLOCK_CR = 0xFFFFFFFFUL;

    MSS_UART_init(APP_UART,
                  MSS_UART_115200_BAUD,
                  MSS_UART_DATA_8_BITS | MSS_UART_NO_PARITY | MSS_UART_ONE_STOP_BIT);

    PRINT_STRING("\r\n=======================================================\r\n");
    PRINT_STRING(" PolarFire SoC - FreeRTOS + lwIP Network Engine (U54_1)\r\n");
    PRINT_STRING("=======================================================\r\n");

    /* Route RISC-V traps/interrupts to FreeRTOS's assembly trap handler */
    extern void freertos_risc_v_trap_handler(void);
    write_csr(mtvec, (uint64_t)freertos_risc_v_trap_handler);

    /* 1. Bring up MAC/PHY hardware and DMA rings */
    low_level_init();

    /* 2. Initialize port software contexts, lwIP stack, and per-port RX tasks */
    net_lwip_init();

    /* 3. Enable PLIC interrupts for all configured MAC ports at priority 2 */
    mac_hw_enable_irqs(2U);

    (void)xTaskCreate(phy_monitor_task, "PHY_MON", 2048U, NULL, tskIDLE_PRIORITY + 2, NULL);
    (void)xTaskCreate(cli_task, "CLI_TASK", 2048U, NULL, tskIDLE_PRIORITY + 1, NULL);

    PRINT_STRING("[INIT] Starting FreeRTOS Kernel Scheduler on U54_1...\r\n");
    vTaskStartScheduler();

    /* Should never be reached once the FreeRTOS scheduler is running */
    for (;;) {
    }
}

/**
 * @brief Halts with interrupts disabled when a `configASSERT()` condition fails.
 */
void vAssertCalled(void)
{
    taskDISABLE_INTERRUPTS();
    PRINT_STRING("\r\n[CRITICAL ERROR] FreeRTOS configASSERT() Failed!\r\n");
    for (;;) {
    }
}

/**
 * @brief Logs a critical error and halts when `pvPortMalloc()` runs out of FreeRTOS heap.
 */
void vApplicationMallocFailedHook(void)
{
    taskDISABLE_INTERRUPTS();
    PRINT_STRING("\r\n[CRITICAL ERROR] FreeRTOS pvPortMalloc Failed!\r\n");
    for (;;) {
    }
}

extern void handle_m_ext_interrupt(void);

/**
 * @brief Dispatches external machine interrupts from FreeRTOS trap entry to PLIC (`handle_m_ext_interrupt`).
 */
void freertos_risc_v_application_interrupt_handler(uint32_t mcause)
{
    (void)mcause;
    handle_m_ext_interrupt();
}

/**
 * @brief Reports the offending task name over UART and halts on stack overflow detection.
 */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    taskDISABLE_INTERRUPTS();
    PRINT_STRING("\r\n[CRITICAL ERROR] FreeRTOS Stack Overflow in Task: ");
    if (pcTaskName != NULL) {
        PRINT_STRING(pcTaskName);
    }
    PRINT_STRING("\r\nSystem Halting.\r\n");
    for (;;) {
    }
}