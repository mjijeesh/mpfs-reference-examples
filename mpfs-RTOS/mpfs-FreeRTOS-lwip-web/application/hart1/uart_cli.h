/* uart_cli.h */
#ifndef UART_CLI_H
#define UART_CLI_H

#include "lwip/apps/lwiperf.h"

/**
 * @brief FreeRTOS task entry point for the interactive UART command-line interface.
 */
void cli_task(void *pvParameters);

/**
 * @brief Prints formatted network status for all configured ports.
 */
void print_status(void);

/**
 * @brief Prints the available CLI commands and active network services.
 */
void print_help(void);

/**
 * @brief lwIP iPerf TCP server completion callback that logs transfer duration and bandwidth.
 */
void my_iperf_report_cb(void *arg, enum lwiperf_report_type report_type,
                        const ip_addr_t *local_addr, u16_t local_port,
                        const ip_addr_t *remote_addr, u16_t remote_port,
                        u32_t bytes_transferred, u32_t ms_duration, u32_t bandwidth_kbitpsec);

#endif /* UART_CLI_H */