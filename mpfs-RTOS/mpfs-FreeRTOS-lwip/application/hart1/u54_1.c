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

/* External assembly trap entry provided by the FreeRTOS RISC-V port */
extern void freertos_risc_v_trap_handler(void);

/* External PLIC external interrupt dispatcher */
extern void handle_m_ext_interrupt(void);

/**
 * @brief Application entry point executed on PolarFire SoC hart U54_1.
 *
 * Brings up base clocks, UART console, PLIC, and the FreeRTOS trap vector,
 * initializes MAC/PHY hardware and DMA rings (`low_level_init`), initializes
 * per-port software state, lwIP (`tcpip_thread`), and RX worker tasks
 * (`net_lwip_init`), creates `PHY_MON` and `CLI_TASK`, and starts the FreeRTOS
 * scheduler. MAC PLIC interrupts are enabled inside `phy_monitor_task` after
 * the scheduler is active so tasks and `netif` instances are ready first.
 */
void u54_1(void)
{
    /* Clear scratch, cause, and exception PC CSRs before configuring traps */
    write_csr(mscratch, 0);
    write_csr(mcause, 0);
    write_csr(mepc, 0);

    /* Initialize the Platform-Level Interrupt Controller (PLIC) */
    PLIC_init();

    /* Release peripheral soft resets and enable all subsystem clocks */
    SYSREG->SOFT_RESET_CR = 0U;
    SYSREG->SUBBLK_CLOCK_CR = 0xFFFFFFFFUL;

    /* Initialize primary UART console at 115200 8N1 for polled early/critical logs */
    MSS_UART_init(APP_UART,
                  MSS_UART_115200_BAUD,
                  MSS_UART_DATA_8_BITS | MSS_UART_NO_PARITY | MSS_UART_ONE_STOP_BIT);

    PRINT_STRING("\r\n=======================================================\r\n");
    PRINT_STRING(" PolarFire SoC - FreeRTOS + lwIP Network Engine (U54_1)\r\n");
    PRINT_STRING("=======================================================\r\n");

    /* Route RISC-V traps/interrupts to FreeRTOS's assembly trap handler */
    write_csr(mtvec, (uint64_t)freertos_risc_v_trap_handler);

    /* 1. Bring up MAC/PHY hardware, MDIO management, and DMA descriptor rings */
    low_level_init();

    /* 2. Initialize port software state, lwIP stack/services, and per-port RX tasks */
    net_lwip_init();

    /* 3. Create supervisor task (which enables MAC PLIC IRQs after startup) and UART CLI */
    (void)xTaskCreate(phy_monitor_task, "PHY_MON", 2048U, NULL, tskIDLE_PRIORITY + 2, NULL);
    (void)xTaskCreate(cli_task, "CLI_TASK", 2048U, NULL, tskIDLE_PRIORITY + 1, NULL);

    /* 4. Hand control over to the FreeRTOS scheduler */
    PRINT_STRING("[INIT] Starting FreeRTOS Kernel Scheduler on U54_1...\r\n");
    vTaskStartScheduler();

    /* Should never be reached once the FreeRTOS scheduler is running */
    for (;;) {
    }
}

/**
 * @brief FreeRTOS assertion failure hook (`configASSERT`).
 *
 * Disables interrupts, prints a diagnostic message directly to UART, and halts.
 */
void vAssertCalled(void)
{
    taskDISABLE_INTERRUPTS();
    PRINT_STRING("\r\n[CRITICAL ERROR] FreeRTOS configASSERT() Failed!\r\n");
    for (;;) {
    }
}

/**
 * @brief FreeRTOS heap allocation failure hook (`configUSE_MALLOC_FAILED_HOOK`).
 *
 * Disables interrupts, reports that `pvPortMalloc()` failed, and halts.
 */
void vApplicationMallocFailedHook(void)
{
    taskDISABLE_INTERRUPTS();
    PRINT_STRING("\r\n[CRITICAL ERROR] FreeRTOS pvPortMalloc Failed!\r\n");
    for (;;) {
    }
}

/**
 * @brief FreeRTOS RISC-V external interrupt handler hook.
 *
 * Invoked from `freertos_risc_v_trap_handler` for external interrupts and
 * forwards execution to `handle_m_ext_interrupt()` to service PLIC sources.
 *
 * @param mcause Machine cause register value passed by the FreeRTOS port.
 */
void freertos_risc_v_application_interrupt_handler(uint32_t mcause)
{
    (void)mcause;
    handle_m_ext_interrupt();
}

/**
 * @brief FreeRTOS stack overflow hook (`configCHECK_FOR_STACK_OVERFLOW`).
 *
 * Disables interrupts, prints the name of the offending task to UART, and halts.
 *
 * @param xTask       Handle of the task whose stack overflowed (unused).
 * @param pcTaskName  Null-terminated name string of the overflowing task.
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