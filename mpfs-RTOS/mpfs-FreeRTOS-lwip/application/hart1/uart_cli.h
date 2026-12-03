/* uart_cli.h */
#ifndef UART_CLI_H
#define UART_CLI_H

#include "lwip/apps/lwiperf.h"

/**
 * @brief FreeRTOS task entry point for the interactive UART command-line interface.
 *
 * @param pvParameters Unused task parameter.
 */
void cli_task(void *pvParameters);

/**
 * @brief Prints formatted status blocks for all initialized network ports.
 */
void print_status(void);

/**
 * @brief Prints available CLI commands and active TCP/UDP network service ports.
 */
void print_help(void);

/**
 * @brief lwIP iPerf TCP server completion callback that logs transferred data and bandwidth.
 *
 * @param arg               Unused callback context.
 * @param report_type       iPerf report type.
 * @param local_addr        Local interface IP address.
 * @param local_port        Local TCP port.
 * @param remote_addr       Remote iPerf client IP address.
 * @param remote_port       Remote iPerf client TCP port.
 * @param bytes_transferred Total bytes transferred during the test.
 * @param ms_duration       Test duration in milliseconds.
 * @param bandwidth_kbitpsec Measured throughput in kilobits per second.
 */
void my_iperf_report_cb(void *arg, enum lwiperf_report_type report_type,
                        const ip_addr_t *local_addr, u16_t local_port,
                        const ip_addr_t *remote_addr, u16_t remote_port,
                        u32_t bytes_transferred, u32_t ms_duration, u32_t bandwidth_kbitpsec);

#endif /* UART_CLI_H */