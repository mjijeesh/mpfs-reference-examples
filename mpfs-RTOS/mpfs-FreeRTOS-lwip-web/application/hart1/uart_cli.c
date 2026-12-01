/* uart_cli.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "uart_cli.h"
#include "app_shared.h"
#include "net_tasks.h"

#include "lwip/dhcp.h"
#include "lwip/raw.h"
#include "lwip/icmp.h"
#include "lwip/etharp.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/icmp.h"

/**
 * @brief Polls UART for a single character and assembles a complete command line.
 *
 * Echoes printable characters, handles backspace/DEL editing, and returns `true`
 * with a NUL-terminated string in `line_buf` once `\r` or `\n` is received.
 */
static bool get_cli_line(char *line_buf, size_t max_len)
{
    static size_t idx = 0; /* Current write position across polled UART calls */
    uint8_t rx_byte = 0;

    if (MSS_UART_get_rx(APP_UART, &rx_byte, 1) > 0) {
        if (rx_byte == '\r' || rx_byte == '\n') {
            PRINT_STRING("\r\n");
            line_buf[idx] = '\0';
            idx = 0;
            return true;
        } else if (rx_byte == '\b' || rx_byte == 0x7F) {
            if (idx > 0) {
                idx--;
                PRINT_STRING("\b \b");
            }
        } else if (idx < max_len - 1 && rx_byte >= 32 && rx_byte <= 126) {
            uint8_t echo[2] = { rx_byte, 0 };
            PRINT_STRING(echo);
            line_buf[idx++] = (char)rx_byte;
        }
    }
    return false;
}

/**
 * @brief lwIP RAW PCB receive callback for incoming ICMP packets.
 *
 * Skips the 20-byte IPv4 header, checks for ICMP Echo Reply (`ICMP_ER`), logs
 * the sender address and sequence number, frees the pbuf, and consumes the packet.
 */
static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)arg;
    (void)pcb;
    if (p->tot_len >= (20 + sizeof(struct icmp_echo_hdr))) {
        struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)((u8_t *)p->payload + 20);
        if (ICMPH_TYPE(iecho) == ICMP_ER) {
            char buf[128];
            (void)snprintf(buf, sizeof(buf),
                           "[DEBUG] ICMP Echo Reply from %s (Seq: %u)\r\neth-cli> ",
                           ipaddr_ntoa(addr), lwip_ntohs(iecho->seqno));
            log_msg(buf);
            pbuf_free(p);
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Constructs and transmits a 32-byte payload ICMP Echo Request to `ip1.ip2.ip3.ip4`.
 *
 * Lazily creates and binds a single ICMP `raw_pcb` on first call, computes the
 * ICMP checksum over header + payload, and sends via `raw_sendto()`.
 */
static void send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4)
{
    static struct raw_pcb *ping_pcb = NULL; /* Reusable ICMP raw socket PCB */
    static u16_t ping_seq = 0;             /* Monotonic sequence counter for echo requests */
    ip_addr_t target;
    IP4_ADDR(&target, ip1, ip2, ip3, ip4);

    if (ping_pcb == NULL) {
        ping_pcb = raw_new(IP_PROTO_ICMP);
        if (ping_pcb == NULL) {
            return;
        }
        raw_recv(ping_pcb, ping_recv_cb, NULL);
        (void)raw_bind(ping_pcb, IP_ADDR_ANY);
    }

    struct pbuf *p = pbuf_alloc(PBUF_RAW, sizeof(struct icmp_echo_hdr) + 32, PBUF_RAM);
    if (p == NULL) {
        return;
    }

    struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(iecho, ICMP_ECHO);
    ICMPH_CODE_SET(iecho, 0);
    iecho->chksum = 0;
    iecho->id = 0xAFAF;
    iecho->seqno = lwip_htons(++ping_seq);
    memset((char *)iecho + sizeof(struct icmp_echo_hdr), 'a', 32);
    iecho->chksum = inet_chksum(iecho, p->len);

    char dbg[128];
    (void)snprintf(dbg, sizeof(dbg),
                   "[DEBUG] Transmitting ICMP Echo Request to %u.%u.%u.%u (Seq: %u)\r\n",
                   ip1, ip2, ip3, ip4, ping_seq);
    log_msg(dbg);

    (void)raw_sendto(ping_pcb, p, &target);
    pbuf_free(p);
}

/**
 * @brief Formats and logs iPerf test completion metrics (KB transferred, duration, Mbps).
 */
void my_iperf_report_cb(void *arg, enum lwiperf_report_type report_type,
                        const ip_addr_t *local_addr, u16_t local_port,
                        const ip_addr_t *remote_addr, u16_t remote_port,
                        u32_t bytes_transferred, u32_t ms_duration, u32_t bandwidth_kbitpsec)
{
    (void)arg;
    (void)report_type;
    (void)local_addr;
    (void)local_port;
    (void)remote_addr;
    (void)remote_port;

    char buf[160];
    (void)snprintf(buf, sizeof(buf),
                   "\r\n[IPERF REPORT] Transferred: %lu KB | Duration: %lu ms | Bandwidth: %lu.%02lu Mbps\r\neth-cli> ",
                   (unsigned long)(bytes_transferred / 1024U),
                   (unsigned long)ms_duration,
                   (unsigned long)(bandwidth_kbitpsec / 1000U),
                   (unsigned long)((bandwidth_kbitpsec % 1000U) / 10U));
    log_msg(buf);
}

/**
 * @brief Prints the CLI command reference and active network service ports.
 */
void print_help(void)
{
    log_msg("\r\n======================== Available CLI Commands ========================\r\n");
    log_msg("  help                         - Display this command menu\r\n");
    log_msg("  status [port]                - Show status for all ports or [port]\r\n");
    log_msg("  monitor <on|off>             - Toggle real-time packet monitor\r\n");
    log_msg("  dhcp [port]                  - Re-trigger DHCP on [port] (default 0)\r\n");
    log_msg("  ping <ip1.ip2.ip3.ip4>       - Send ICMP Echo Request\r\n");
    log_msg("  arp <ip> [port]              - Send ARP Request on [port] (default 0)\r\n");
    log_msg("------------------------------------------------------------------------\r\n");
    log_msg("  HTTP Web Server: Port 80 | iPerf Server: Port 5001\r\n");
    log_msg("========================================================================\r\n");
}

/**
 * @brief Prints detailed MAC, link, IPv4, DHCP, and packet statistics for one port `idx`.
 */
static void print_single_port_status(uint32_t idx)
{
    char info[448];
    char ip_str[16], nm_str[16], gw_str[16];
    struct netif *nif = net_port_get_netif(idx);
    net_port_status_t st;

    if ((nif == NULL) || !net_port_get_status(idx, &st)) {
        return;
    }

    ipaddr_ntoa_r(&nif->ip_addr, ip_str, sizeof(ip_str));
    ipaddr_ntoa_r(&nif->netmask, nm_str, sizeof(nm_str));
    ipaddr_ntoa_r(&nif->gw, gw_str, sizeof(gw_str));

    const char *dhcp_status_str = "DISABLED (Static)";
#if LWIP_DHCP
    if (dhcp_supplied_address(nif)) {
        dhcp_status_str = "BOUND (Dynamic IP)";
    } else if (st.dhcp_fallback_active) {
        dhcp_status_str = "FALLBACK (Static IP)";
    } else if (st.dhcp_requested) {
        dhcp_status_str = "DISCOVERING...";
    }
#endif

    (void)snprintf(info, sizeof(info),
                   "\r\n[PORT %u: %c%c - %s]%s\r\n"
                   "  MAC          : %02X:%02X:%02X:%02X:%02X:%02X\r\n"
                   "  Link / IF    : %s / %s\r\n"
                   "  IPv4 / Mask  : %s / %s\r\n"
                   "  Gateway      : %s\r\n"
                   "  DHCP State   : %s\r\n"
                   "  Tx / Rx Pkts : %lu / %lu\r\n",
                   (unsigned int)idx, nif->name[0], nif->name[1], net_port_label(idx),
                   (netif_default == nif) ? " [DEFAULT]" : "",
                   nif->hwaddr[0], nif->hwaddr[1], nif->hwaddr[2],
                   nif->hwaddr[3], nif->hwaddr[4], nif->hwaddr[5],
                   st.link_up ? "UP" : "DOWN",
                   netif_is_up(nif) ? "UP" : "DOWN",
                   ip_str, nm_str, gw_str,
                   dhcp_status_str,
                   (unsigned long)st.tx_count,
                   (unsigned long)st.rx_count);
    log_msg(info);
}

/**
 * @brief Iterates over all initialized ports and prints each port's status block.
 */
void print_status(void)
{
    uint32_t count = net_port_count();
    for (uint32_t i = 0U; i < count; ++i) {
        print_single_port_status(i);
    }
}

/**
 * @brief Parses an optional unsigned decimal port index from CLI argument text (defaults to 0).
 */
static uint32_t parse_port_arg(const char *s)
{
    while (*s == ' ') {
        s++;
    }
    if (*s == '\0') {
        return 0U;
    }
    return (uint32_t)strtoul(s, NULL, 10);
}

/**
 * @brief Main FreeRTOS CLI loop that reads lines from UART and dispatches commands.
 *
 * Sleeps 10 ms between poll iterations so lower-priority tasks and idle hooks run smoothly.
 */
void cli_task(void *pvParameters)
{
    (void)pvParameters;
    char cli_input[128]; /* Line buffer for one entered CLI command */

    PRINT_STRING("eth-cli> ");

    for (;;) {
        if (get_cli_line(cli_input, sizeof(cli_input))) {
            char *cmd = cli_input;
            while (*cmd == ' ') {
                cmd++;
            }

            if ((strcmp(cmd, "help") == 0) || (strcmp(cmd, "?") == 0)) {
                print_help();
            } else if (strcmp(cmd, "status") == 0) {
                print_status();
            } else if (strncmp(cmd, "status ", 7) == 0) {
                uint32_t idx = parse_port_arg(cmd + 7);
                if (idx < net_port_count()) {
                    print_single_port_status(idx);
                } else {
                    log_msg("Invalid port index.\r\n");
                }
            } else if (strcmp(cmd, "monitor on") == 0) {
                g_debug_monitor = true;
                log_msg("[DEBUG] Real-time traffic monitoring ENABLED.\r\n");
            } else if (strcmp(cmd, "monitor off") == 0) {
                g_debug_monitor = false;
                log_msg("[DEBUG] Real-time traffic monitoring DISABLED.\r\n");
            } else if ((strcmp(cmd, "dhcp") == 0) || (strncmp(cmd, "dhcp ", 5) == 0)) {
                uint32_t idx = (cmd[4] == ' ') ? parse_port_arg(cmd + 5) : 0U;
                if (net_port_trigger_dhcp(idx)) {
                    char msg[96];
                    (void)snprintf(msg, sizeof(msg), "[DEBUG] Re-triggering DHCP on port %u...\r\n",
                                   (unsigned int)idx);
                    log_msg(msg);
                } else {
                    log_msg("Invalid port index or DHCP disabled.\r\n");
                }
            } else if (strncmp(cmd, "arp ", 4) == 0) {
                uint32_t ip1 = 0, ip2 = 0, ip3 = 0, ip4 = 0;
                uint32_t idx = 0U;
                char ip_part[32] = {0};
                int parsed = sscanf(cmd + 4, "%31s %u", ip_part, &idx);
                if ((parsed >= 1) && (sscanf(ip_part, "%u.%u.%u.%u", &ip1, &ip2, &ip3, &ip4) == 4)) {
                    if (net_port_send_arp(idx, (uint8_t)ip1, (uint8_t)ip2, (uint8_t)ip3, (uint8_t)ip4)) {
                        char dbg[128];
                        (void)snprintf(dbg, sizeof(dbg),
                                       "[DEBUG] ARP Request for %u.%u.%u.%u on port %u\r\n",
                                       ip1, ip2, ip3, ip4, (unsigned int)idx);
                        log_msg(dbg);
                    } else {
                        log_msg("Invalid port index.\r\n");
                    }
                } else {
                    log_msg("Usage: arp <ip1.ip2.ip3.ip4> [port]\r\n");
                }
            } else if (strncmp(cmd, "ping ", 5) == 0) {
                uint32_t ip1 = 0, ip2 = 0, ip3 = 0, ip4 = 0;
                if (sscanf(cmd + 5, "%u.%u.%u.%u", &ip1, &ip2, &ip3, &ip4) == 4) {
                    send_ping((uint8_t)ip1, (uint8_t)ip2, (uint8_t)ip3, (uint8_t)ip4);
                } else {
                    log_msg("Usage: ping <ip1.ip2.ip3.ip4>\r\n");
                }
            } else if (strlen(cmd) > 0) {
                log_msg("Unknown command. Type 'help' for available CLI commands.\r\n");
            }

            PRINT_STRING("eth-cli> ");
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}