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
 * @brief Polls UART for characters and builds a complete command line in `line_buf`.
 *
 * Handles backspace/DEL editing and echoes printable ASCII characters.
 *
 * @param line_buf Output buffer receiving the null-terminated command line.
 * @param max_len  Capacity of `line_buf` in bytes.
 * @return `true` when a full line (`\r` or `\n`) is completed, `false` otherwise.
 */
static bool get_cli_line(char *line_buf, size_t max_len)
{
    static size_t idx = 0; /* Write offset for the line currently being typed */
    uint8_t rx_byte = 0;   /* Single byte read from UART RX FIFO */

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
            uint8_t echo[2] = { rx_byte, 0 }; /* Null-terminated single-character echo string */
            PRINT_STRING(echo);
            line_buf[idx++] = (char)rx_byte;
        }
    }
    return false;
}

/**
 * @brief lwIP RAW PCB callback for incoming ICMP packets.
 *
 * @param arg  Unused callback argument.
 * @param pcb  RAW PCB receiving the packet.
 * @param p    Received packet buffer.
 * @param addr Source IPv4 address of the sender.
 * @return `1` if an ICMP Echo Reply was handled, `0` otherwise.
 */
static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)arg;
    (void)pcb;
    if (p->tot_len >= (20 + sizeof(struct icmp_echo_hdr))) {
        struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)((u8_t *)p->payload + 20);
        if (ICMPH_TYPE(iecho) == ICMP_ER) {
            char buf[128]; /* Formatted ICMP reply message */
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
 * @brief Allocates and sends a 32-byte payload ICMP Echo Request to `ip1.ip2.ip3.ip4`.
 *
 * @param ip1 First IPv4 octet.
 * @param ip2 Second IPv4 octet.
 * @param ip3 Third IPv4 octet.
 * @param ip4 Fourth IPv4 octet.
 */
static void send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4)
{
    static struct raw_pcb *ping_pcb = NULL; /* Lazily created ICMP RAW PCB */
    static u16_t ping_seq = 0;             /* Sequence number counter for ping requests */
    ip_addr_t target;                      /* Destination IPv4 address */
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

    char dbg[128]; /* Formatted ping transmit log */
    (void)snprintf(dbg, sizeof(dbg),
                   "[DEBUG] Transmitting ICMP Echo Request to %u.%u.%u.%u (Seq: %u)\r\n",
                   ip1, ip2, ip3, ip4, ping_seq);
    log_msg(dbg);

    (void)raw_sendto(ping_pcb, p, &target);
    pbuf_free(p);
}

/**
 * @brief Formats and logs iPerf test completion metrics.
 *
 * @param arg                Unused callback context.
 * @param report_type        iPerf report type.
 * @param local_addr         Local interface address.
 * @param local_port         Local TCP port.
 * @param remote_addr        Remote peer IP address.
 * @param remote_port        Remote peer TCP port.
 * @param bytes_transferred  Total bytes transferred.
 * @param ms_duration        Duration in milliseconds.
 * @param bandwidth_kbitpsec Bandwidth in kbps.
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

    char buf[160]; /* Formatted iPerf summary line */
    (void)snprintf(buf, sizeof(buf),
                   "\r\n[IPERF REPORT] Transferred: %lu KB | Duration: %lu ms | Bandwidth: %lu.%02lu Mbps\r\neth-cli> ",
                   (unsigned long)(bytes_transferred / 1024U),
                   (unsigned long)ms_duration,
                   (unsigned long)(bandwidth_kbitpsec / 1000U),
                   (unsigned long)((bandwidth_kbitpsec % 1000U) / 10U));
    log_msg(buf);
}

/**
 * @brief Prints CLI usage help and active service ports.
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
 * @brief Prints MAC, link, IPv4, DHCP, and packet statistics for a single port.
 *
 * @param idx Zero-based port index to display.
 */
static void print_single_port_status(uint32_t idx)
{
    char info[448];               /* Formatted multi-line status block */
    char ip_str[16], nm_str[16], gw_str[16]; /* Dotted-quad IPv4 strings */
    struct netif *nif = net_port_get_netif(idx);
    net_port_status_t st;

    if ((nif == NULL) || !net_port_get_status(idx, &st)) {
        return;
    }

    ipaddr_ntoa_r(&nif->ip_addr, ip_str, sizeof(ip_str));
    ipaddr_ntoa_r(&nif->netmask, nm_str, sizeof(nm_str));
    ipaddr_ntoa_r(&nif->gw, gw_str, sizeof(gw_str));

    const char *dhcp_status_str = "DISABLED (Static)"; /* Human-readable DHCP state */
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
 * @brief Prints status blocks for all initialized ports.
 */
void print_status(void)
{
    uint32_t count = net_port_count(); /* Total active ports */
    for (uint32_t i = 0U; i < count; ++i) {
        print_single_port_status(i);
    }
}

/**
 * @brief Parses an optional unsigned decimal port index from `s`, defaulting to `0`.
 *
 * @param s Argument string following a command name.
 * @return Parsed port index, or `0U` if empty/whitespace-only.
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
 * @brief FreeRTOS task running the interactive UART CLI loop.
 *
 * @param pvParameters Unused task parameter.
 */
void cli_task(void *pvParameters)
{
    (void)pvParameters;
    char cli_input[128]; /* Buffer holding one completed CLI command line */

    PRINT_STRING("eth-cli> ");

    for (;;) {
        if (get_cli_line(cli_input, sizeof(cli_input))) {
            char *cmd = cli_input; /* Pointer to trimmed command start */
            while (*cmd == ' ') {
                cmd++;
            }

            if ((strcmp(cmd, "help") == 0) || (strcmp(cmd, "?") == 0)) {
                print_help();
            } else if (strcmp(cmd, "status") == 0) {
                print_status();
            } else if (strncmp(cmd, "status ", 7) == 0) {
                uint32_t idx = parse_port_arg(cmd + 7); /* Requested port index */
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
                uint32_t idx = (cmd[4] == ' ') ? parse_port_arg(cmd + 5) : 0U; /* Target port for DHCP */
                if (net_port_trigger_dhcp(idx)) {
                    char msg[96]; /* DHCP trigger confirmation message */
                    (void)snprintf(msg, sizeof(msg), "[DEBUG] Re-triggering DHCP on port %u...\r\n",
                                   (unsigned int)idx);
                    log_msg(msg);
                } else {
                    log_msg("Invalid port index or DHCP disabled.\r\n");
                }
            } else if (strncmp(cmd, "arp ", 4) == 0) {
                uint32_t ip1 = 0, ip2 = 0, ip3 = 0, ip4 = 0; /* Target IPv4 octets */
                uint32_t idx = 0U;                         /* Target port index (default 0) */
                char ip_part[32] = {0};                    /* IPv4 token buffer */
                int parsed = sscanf(cmd + 4, "%31s %u", ip_part, &idx); /* Count of parsed tokens */
                if ((parsed >= 1) && (sscanf(ip_part, "%u.%u.%u.%u", &ip1, &ip2, &ip3, &ip4) == 4)) {
                    if (net_port_send_arp(idx, (uint8_t)ip1, (uint8_t)ip2, (uint8_t)ip3, (uint8_t)ip4)) {
                        char dbg[128]; /* ARP request confirmation message */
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
                uint32_t ip1 = 0, ip2 = 0, ip3 = 0, ip4 = 0; /* Target IPv4 octets */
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