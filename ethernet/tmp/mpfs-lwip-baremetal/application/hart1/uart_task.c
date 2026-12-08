/* uart_task.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "board_config.h"
#include "mac_hw.h"
#include "net_task.h"
#include "tftp_server_app.h"
#include "uart_task.h"

/* External restart routine implemented by the U54_1 application entry file */
extern void hart1_soft_restart(void);

/* Maximum single CLI command line length including NUL terminator */
#define UART_TASK_LINE_MAX 128U

void uart_task_puts(const char *s)
{
    if (s != NULL) {
        MSS_UART_polled_tx_string(APP_UART, (const uint8_t *)s);
    }
}

/**
 * @brief Parses a dotted-quad IPv4 string into a 4-byte array (`out[0..3]`).
 */
static bool parse_ipv4(const char *s, uint8_t out[4])
{
    uint32_t o1 = 0U, o2 = 0U, o3 = 0U, o4 = 0U;
    if ((s == NULL) || (sscanf(s, "%u.%u.%u.%u", &o1, &o2, &o3, &o4) != 4)) {
        return false;
    }
    if ((o1 > 255U) || (o2 > 255U) || (o3 > 255U) || (o4 > 255U)) {
        return false;
    }
    out[0] = (uint8_t)o1;
    out[1] = (uint8_t)o2;
    out[2] = (uint8_t)o3;
    out[3] = (uint8_t)o4;
    return true;
}

/**
 * @brief Parses an optional unsigned port index from `s`, defaulting to `0U` when empty.
 */
static uint32_t parse_port_default_zero(const char *s)
{
    if (s == NULL) {
        return 0U;
    }
    while (*s == ' ') {
        s++;
    }
    if (*s == '\0') {
        return 0U;
    }
    return (uint32_t)strtoul(s, NULL, 10);
}

void uart_task_print_help(void)
{
    uart_task_puts(
        "\r\n========================================================================\r\n"
        " PolarFire SoC Bare-Metal Network CLI\r\n"
        "========================================================================\r\n"
        "  help / ?                     - Show this command reference\r\n"
        "  status                       - Show link, MAC, IPv4, and RX/TX counts\r\n"
        "  dhcp [port]                  - Restart DHCP on [port] (default: 0)\r\n"
        "  ping <ip> [port]             - Send 32B ICMP Echo Request (default port: 0)\r\n"
        "  tftp                         - Print TFTP RAM-disk info\r\n"
        "  reset                        - Restart hart1 app (keeps bootloader running)\r\n"
        "------------------------------------------------------------------------\r\n"
        "  Active Services: HTTP Server (TCP/80) | TFTP Server (UDP/69)\r\n"
        "========================================================================\r\n");
}

/**
 * @brief Reads one UART character without blocking and assembles a complete command line.
 */
static bool read_line_nonblocking(char *buf, size_t max_len)
{
    static size_t idx = 0U;
    uint8_t ch = 0U;

    if (MSS_UART_get_rx(APP_UART, &ch, 1U) > 0U) {
        if ((ch == '\r') || (ch == '\n')) {
            uart_task_puts("\r\n");
            buf[idx] = '\0';
            idx = 0U;
            return true;
        } else if ((ch == '\b') || (ch == 0x7FU)) {
            /* Handle backspace/DEL with console erase sequence */
            if (idx > 0U) {
                idx--;
                uart_task_puts("\b \b");
            }
        } else if ((idx < (max_len - 1U)) && (ch >= 32U) && (ch <= 126U)) {
            uint8_t echo[2] = { ch, 0U };
            uart_task_puts((const char *)echo);
            buf[idx++] = (char)ch;
        }
    }
    return false;
}

void uart_task_poll(void)
{
    static char line[UART_TASK_LINE_MAX];
    static bool prompt_shown = false;

    if (!prompt_shown) {
        uart_task_puts("eth-cli> ");
        prompt_shown = true;
    }

    if (read_line_nonblocking(line, sizeof(line))) {
        char *cmd = line;
        while (*cmd == ' ') {
            cmd++;
        }

        if ((strcmp(cmd, "help") == 0) || (strcmp(cmd, "?") == 0)) {
            uart_task_print_help();
        } else if (strcmp(cmd, "status") == 0) {
            net_lwip_print_status();
        } else if (strcmp(cmd, "tftp") == 0) {
            tftp_server_print_info();
        } else if ((strcmp(cmd, "dhcp") == 0) || (strncmp(cmd, "dhcp ", 5) == 0)) {
            uint32_t port_idx = (cmd[4] == ' ') ? parse_port_default_zero(cmd + 5) : 0U;
            if (port_idx < mac_hw_port_count()) {
                char msg[96];
                (void)snprintf(msg, sizeof(msg), "[DHCP] Re-triggering DHCP on port %u (%s)...\r\n",
                               (unsigned int)port_idx, mac_hw_if_name(port_idx));
                uart_task_puts(msg);
                if (!net_lwip_trigger_dhcp(port_idx)) {
                    uart_task_puts("[DHCP] Failed to trigger DHCP.\r\n");
                }
            } else {
                uart_task_puts("[ERR] Invalid port index. Usage: dhcp [port]\r\n");
            }
        } else if (strncmp(cmd, "ping ", 5) == 0) {
            char ip_str[32] = {0};
            uint32_t port_idx = 0U;
            uint8_t ip[4] = {0};
            int args = sscanf(cmd + 5, "%31s %u", ip_str, &port_idx);

            if ((args >= 1) && parse_ipv4(ip_str, ip) && (port_idx < mac_hw_port_count())) {
                if (!net_lwip_send_ping(ip[0], ip[1], ip[2], ip[3], port_idx)) {
                    uart_task_puts("[PING] Failed to queue/send Echo Request.\r\n");
                }
            } else {
                uart_task_puts("Usage: ping <ip1.ip2.ip3.ip4> [port]\r\n");
            }
        } else if (strcmp(cmd, "reset") == 0) {
            hart1_soft_restart();
        } else if (cmd[0] != '\0') {
            uart_task_puts("Unknown command. Type 'help' for available commands.\r\n");
        }

        uart_task_puts("eth-cli> ");
    }
}