/* net_task.c */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"
#include "mac_hw.h"
#include "net_task.h"

#include "lwip/init.h"
#include "lwip/netif.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/timeouts.h"
#include "lwip/ip4_addr.h"
#include "netif/ethernet.h"

#include "lwip/raw.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/icmp.h"

/* RISC-V CLINT mtime register address (1 MHz tick base on PolarFire SoC) */
#define CLINT_MTIME_ADDR        0x0200BFF8UL

/* Maximum raw Ethernet frame size buffered from MAC RX callback */
#define PACKET_MAX              1518U

/* Minimum Ethernet payload+header size passed to hardware TX */
#define ETH_MIN_LEN             60U

/* Timeout (ms) after link-up before DHCP falls back to configured static IPv4 */
#define DHCP_FALLBACK_MS        20000U

/* Per-port lock-free SPSC ring depth for ISR-to-main-loop frame handoff */
#if defined(MEM_TARGET_LIM)
#define RX_QUEUE_SIZE           8U
#else
#define RX_QUEUE_SIZE           64U
#endif

/* Maximum supported network ports */
#define NET_MAX_PORTS           32U

/**
 * @brief Buffered raw Ethernet frame transferred from MAC RX callback to `net_lwip_poll()`.
 */
typedef struct {
    uint8_t  data[PACKET_MAX]; /* Raw Ethernet frame bytes */
    uint32_t len;              /* Valid frame length in bytes */
} raw_frame_t;

/**
 * @brief Per-port lwIP state, RX frame queue, packet counters, and link/DHCP tracking.
 */
typedef struct {
    uint32_t          idx;                        /* Port index matching `mac_hw` */
    struct netif      netif;                      /* lwIP network interface instance */
    raw_frame_t       rx_raw_queue[RX_QUEUE_SIZE];/* Ring buffer of frames captured in RX callback */
    volatile uint32_t rx_q_head;                  /* Producer write index (updated in RX callback) */
    volatile uint32_t rx_q_tail;                  /* Consumer read index (updated in `net_lwip_poll`) */
    volatile uint32_t rx_count;                   /* Total frames received on this port */
    volatile uint32_t tx_count;                   /* Total TX completions reported on this port */
    uint8_t           static_ip[4];               /* Fallback static IPv4 address */
    uint8_t           static_mask[4];             /* Fallback static subnet mask */
    uint8_t           static_gw[4];               /* Fallback static default gateway */
    bool              last_link_up;               /* Last observed PHY link state */
    uint8_t           dhcp_done;                  /* `1` once DHCP lease or static fallback is settled */
    uint32_t          link_up_ms;                 /* Timestamp (ms) when link came up / DHCP started */
} net_port_ctx_t;

/* Per-port lwIP contexts and active port count */
static net_port_ctx_t s_ports[NET_MAX_PORTS];
static uint32_t s_port_count = 0U;

/**
 * @brief Writes a null-terminated string to the console UART.
 */
static void net_log(const char *s)
{
    MSS_UART_polled_tx_string(APP_UART, (const uint8_t *)s);
}

/**
 * @brief Reads current elapsed time in milliseconds from CLINT `mtime`.
 */
static uint32_t now_ms(void)
{
    uint64_t ticks = *(volatile uint64_t *)CLINT_MTIME_ADDR;
    return (uint32_t)(ticks / 1000ULL);
}

/**
 * @brief lwIP system time provider returning milliseconds since boot.
 */
u32_t sys_now(void)
{
    return (u32_t)now_ms();
}

/**
 * @brief Converts non-zero/zero duplex indicator to a readable label.
 */
static const char *duplex_to_str(uint8_t full_duplex)
{
    return (full_duplex != 0U) ? "Full-Duplex" : "Half-Duplex";
}

struct netif *net_port_route_src(const ip4_addr_t *src, const ip4_addr_t *dest)
{
    (void)dest;

    if ((src == NULL) || ip4_addr_isany(src)) {
        return NULL;
    }

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        struct netif *netif = &s_ports[i].netif;
        if (netif_is_up(netif) && netif_is_link_up(netif) &&
            !ip4_addr_isany(netif_ip4_addr(netif)) &&
            ip4_addr_cmp(src, netif_ip4_addr(netif))) {
            return netif;
        }
    }

    return NULL;
}

struct netif *net_lwip_get_netif(uint32_t idx)
{
    if (idx >= s_port_count) {
        return NULL;
    }
    return &s_ports[idx].netif;
}

/**
 * @brief MAC TX completion callback; increments per-port TX counter.
 */
static void on_mac_tx_done(uint32_t port_idx, void *user_ctx)
{
    (void)user_ctx;
    if (port_idx < s_port_count) {
        s_ports[port_idx].tx_count++;
    }
}

/**
 * @brief MAC RX callback; pushes incoming frame into per-port queue for `net_lwip_poll()`.
 */
static void on_mac_rx_frame(uint32_t port_idx, const uint8_t *frame, uint32_t len, void *user_ctx)
{
    (void)user_ctx;
    if ((port_idx >= s_port_count) || (frame == NULL) || (len == 0U) || (len > PACKET_MAX)) {
        return;
    }

    net_port_ctx_t *ctx = &s_ports[port_idx];
    ctx->rx_count++;

    /* Drop oldest-overflowing frame only if queue is full rather than blocking in callback */
    uint32_t next = (ctx->rx_q_head + 1U) % RX_QUEUE_SIZE;
    if (next != ctx->rx_q_tail) {
        memcpy(ctx->rx_raw_queue[ctx->rx_q_head].data, frame, len);
        ctx->rx_raw_queue[ctx->rx_q_head].len = len;
        __sync_synchronize();
        ctx->rx_q_head = next;
    }
}

/**
 * @brief lwIP `netif->linkoutput` hook: copies `pbuf` chain into a staging buffer and sends via `mac_hw`.
 */
static err_t low_level_output(struct netif *netif, struct pbuf *p)
{
    net_port_ctx_t *ctx = (net_port_ctx_t *)netif->state;
    static uint8_t tx_staging[MAC_HW_TX_SLOT_SIZE] __attribute__((aligned(16)));

    if ((ctx == NULL) || (p == NULL) || (p->tot_len > PACKET_MAX)) {
        return ERR_BUF;
    }

    if (!mac_hw_tx_ready(ctx->idx)) {
        return ERR_MEM;
    }

    uint32_t len = (uint32_t)pbuf_copy_partial(p, tx_staging, p->tot_len, 0U);
    if (len < ETH_MIN_LEN) {
        memset(&tx_staging[len], 0, ETH_MIN_LEN - len);
        len = ETH_MIN_LEN;
    }

    return mac_hw_send(ctx->idx, tx_staging, len) ? ERR_OK : ERR_MEM;
}

/**
 * @brief lwIP `netif_add()` initialization callback configuring Ethernet fields and MAC address.
 */
static err_t netif_init_cb(struct netif *netif)
{
    net_port_ctx_t *ctx = (net_port_ctx_t *)netif->state;
    const char *if_name = mac_hw_if_name(ctx->idx);

    netif->name[0]    = if_name[0];
    netif->name[1]    = if_name[1];
    netif->output     = etharp_output;
    netif->linkoutput = low_level_output;
    netif->mtu        = 1500U;
    netif->hwaddr_len = 6U;
    mac_hw_copy_mac_addr(ctx->idx, netif->hwaddr);
    netif->flags      = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_LINK_UP;
    return ERR_OK;
}

/**
 * @brief Applies configured fallback static IPv4 address, netmask, and gateway to a port's `netif`.
 */
static void apply_static_ip(net_port_ctx_t *ctx)
{
    ip4_addr_t ip, mask, gw;

    IP4_ADDR(&ip,   ctx->static_ip[0],   ctx->static_ip[1],   ctx->static_ip[2],   ctx->static_ip[3]);
    IP4_ADDR(&mask, ctx->static_mask[0], ctx->static_mask[1], ctx->static_mask[2], ctx->static_mask[3]);
    IP4_ADDR(&gw,   ctx->static_gw[0],   ctx->static_gw[1],   ctx->static_gw[2],   ctx->static_gw[3]);

    netif_set_addr(&ctx->netif, &ip, &mask, &gw);
}

/**
 * @brief Formats and prints link, MAC, IPv4, and RX/TX statistics for a single port.
 */
static void print_single_port_status(net_port_ctx_t *ctx)
{
    char line[256];
    char ip_str[16], mask_str[16], gw_str[16];
    bool link_up = false;
    mss_mac_speed_t speed = MSS_MAC_1000MBPS;
    uint8_t fullduplex = 1U;
    const char *if_name = mac_hw_if_name(ctx->idx);

    (void)mac_hw_link_status(ctx->idx, &link_up, &speed, &fullduplex);

    ip4addr_ntoa_r(netif_ip4_addr(&ctx->netif),    ip_str,   sizeof(ip_str));
    ip4addr_ntoa_r(netif_ip4_netmask(&ctx->netif), mask_str, sizeof(mask_str));
    ip4addr_ntoa_r(netif_ip4_gw(&ctx->netif),      gw_str,   sizeof(gw_str));

    snprintf(line, sizeof(line),
             "\r\n[NET %c%c @ T+%u ms] %s\r\n"
             "[NET %c%c] Link : %s (%s, %s)\r\n"
             "[NET %c%c] MAC  : %02x:%02x:%02x:%02x:%02x:%02x\r\n"
             "[NET %c%c] IP   : %s | Mask: %s | GW: %s\r\n"
             "[NET %c%c] Pkts : RX=%u  TX=%u\r\n",
             if_name[0], if_name[1], (unsigned int)now_ms(), mac_hw_label(ctx->idx),
             if_name[0], if_name[1],
             link_up ? "UP" : "DOWN",
             link_up ? mac_hw_speed_str(speed) : "N/A",
             link_up ? duplex_to_str(fullduplex) : "N/A",
             if_name[0], if_name[1],
             ctx->netif.hwaddr[0], ctx->netif.hwaddr[1], ctx->netif.hwaddr[2],
             ctx->netif.hwaddr[3], ctx->netif.hwaddr[4], ctx->netif.hwaddr[5],
             if_name[0], if_name[1], ip_str, mask_str, gw_str,
             if_name[0], if_name[1],
             (unsigned int)ctx->rx_count, (unsigned int)ctx->tx_count);
    net_log(line);
}

void net_lwip_print_status(void)
{
    for (uint32_t i = 0U; i < s_port_count; ++i) {
        print_single_port_status(&s_ports[i]);
    }
}

void net_lwip_init(void)
{
    char line[192];

    s_port_count = mac_hw_port_count();
    if (s_port_count > NET_MAX_PORTS) {
        s_port_count = NET_MAX_PORTS;
    }

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        memset(&s_ports[i], 0, sizeof(s_ports[i]));
        s_ports[i].idx = i;
        mac_hw_copy_static_ipv4(i, s_ports[i].static_ip,
                                s_ports[i].static_mask,
                                s_ports[i].static_gw);
    }

    mac_hw_set_callbacks(on_mac_rx_frame, on_mac_tx_done, NULL);

    lwip_init();

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        net_port_ctx_t *ctx = &s_ports[i];
        const char *if_name = mac_hw_if_name(i);

        netif_add(&ctx->netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4,
                  ctx, netif_init_cb, ethernet_input);
        if (i == 0U) {
            netif_set_default(&ctx->netif);
        }
        netif_set_up(&ctx->netif);

        /* Start DHCP only when link is already up; otherwise wait for link-up in `net_lwip_poll()` */
        bool link_up = false;
        (void)mac_hw_link_status(i, &link_up, NULL, NULL);
        ctx->last_link_up = link_up;
        ctx->dhcp_done = 0U;

        if (link_up) {
            netif_set_link_up(&ctx->netif);
#if LWIP_DHCP
            ctx->link_up_ms = now_ms();
            dhcp_start(&ctx->netif);
            snprintf(line, sizeof(line),
                     "[DHCP %c%c] Link UP at init -> started DHCP discovery (%u ms timeout)...\r\n",
                     if_name[0], if_name[1], (unsigned int)DHCP_FALLBACK_MS);
            net_log(line);
#else
            ctx->dhcp_done = 1U;
            apply_static_ip(ctx);
#endif
        } else {
            netif_set_link_down(&ctx->netif);
#if LWIP_DHCP
            snprintf(line, sizeof(line),
                     "[DHCP %c%c] Link DOWN at init -> waiting for link-up before starting DHCP...\r\n",
                     if_name[0], if_name[1]);
            net_log(line);
#else
            ctx->dhcp_done = 1U;
            apply_static_ip(ctx);
#endif
        }
    }

    net_lwip_print_status();
}

void net_lwip_poll(void)
{
    char line[128];
    bool link_up = false;
    mss_mac_speed_t speed = MSS_MAC_1000MBPS;
    uint8_t fullduplex = 1U;

    /* Advance lwIP ARP, DHCP, TCP, and internal protocol timers */
    sys_check_timeouts();

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        net_port_ctx_t *ctx = &s_ports[i];
        const char *if_name = mac_hw_if_name(i);

        /* Drain all queued RX Ethernet frames into lwIP */
        while (ctx->rx_q_head != ctx->rx_q_tail) {
            uint32_t tail = ctx->rx_q_tail;
            uint32_t len  = ctx->rx_raw_queue[tail].len;
            const uint8_t *data = ctx->rx_raw_queue[tail].data;

            struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
            if (p != NULL) {
                pbuf_take(p, data, (u16_t)len);
                if (ctx->netif.input(p, &ctx->netif) != ERR_OK) {
                    pbuf_free(p);
                }
            }

            __sync_synchronize();
            ctx->rx_q_tail = (tail + 1U) % RX_QUEUE_SIZE;
        }

        if (!mac_hw_link_status(i, &link_up, &speed, &fullduplex)) {
            continue;
        }

        /* Handle PHY link up/down transitions and start a fresh DHCP attempt on link-up */
        if (link_up != ctx->last_link_up) {
            ctx->last_link_up = link_up;
            if (link_up) {
                netif_set_link_up(&ctx->netif);
                ctx->link_up_ms = now_ms();
                ctx->dhcp_done  = 0U;
                snprintf(line, sizeof(line), "\r\n[PHY %c%c] Link UP -> %s %s\r\n",
                         if_name[0], if_name[1],
                         mac_hw_speed_str(speed), duplex_to_str(fullduplex));
                net_log(line);
#if LWIP_DHCP
                dhcp_stop(&ctx->netif);
                netif_set_addr(&ctx->netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
                dhcp_start(&ctx->netif);
#else
                ctx->dhcp_done = 1U;
                apply_static_ip(ctx);
                print_single_port_status(ctx);
#endif
            } else {
                netif_set_link_down(&ctx->netif);
                snprintf(line, sizeof(line), "\r\n[PHY %c%c] Link DOWN\r\n",
                         if_name[0], if_name[1]);
                net_log(line);
            }
        }

#if LWIP_DHCP
        /* Monitor active DHCP lease completion or apply fallback static IPv4 after timeout */
        if (ctx->last_link_up && (ctx->dhcp_done == 0U)) {
            if (dhcp_supplied_address(&ctx->netif)) {
                ctx->dhcp_done = 1U;
                snprintf(line, sizeof(line), "[DHCP %c%c] Lease acquired!\r\n",
                         if_name[0], if_name[1]);
                net_log(line);
                print_single_port_status(ctx);
            } else if ((now_ms() - ctx->link_up_ms) >= DHCP_FALLBACK_MS) {
                ctx->dhcp_done = 1U;
                dhcp_stop(&ctx->netif);
                apply_static_ip(ctx);
                snprintf(line, sizeof(line), "[DHCP %c%c] Timed out -> applied static IPv4.\r\n",
                         if_name[0], if_name[1]);
                net_log(line);
                print_single_port_status(ctx);
            }
        }
#endif
    }
}

bool net_lwip_trigger_dhcp(uint32_t idx)
{
    if (idx >= s_port_count) {
        return false;
    }

    net_port_ctx_t *ctx = &s_ports[idx];
    ctx->dhcp_done  = 0U;
    ctx->link_up_ms = now_ms();

#if LWIP_DHCP
    dhcp_stop(&ctx->netif);
    netif_set_addr(&ctx->netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4);
    if (ctx->last_link_up) {
        dhcp_start(&ctx->netif);
    }
#else
    ctx->dhcp_done = 1U;
    apply_static_ip(ctx);
#endif
    return true;
}

/**
 * @brief Raw IPv4 PCB receive callback that logs incoming ICMP Echo Replies matching our ping ID.
 */
static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)arg;
    (void)pcb;

    /* Skip 20-byte standard IPv4 header to inspect the ICMP header */
    if ((p != NULL) && (p->tot_len >= (20 + (int)sizeof(struct icmp_echo_hdr)))) {
        struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)((u8_t *)p->payload + 20);
        if (ICMPH_TYPE(iecho) == ICMP_ER) {
            char buf[128];
            (void)snprintf(buf, sizeof(buf),
                           "\r\n[PING] Echo Reply from %s (Seq: %u)\r\n",
                           ipaddr_ntoa(addr), (unsigned int)lwip_ntohs(iecho->seqno));
            net_log(buf);
            pbuf_free(p);
            return 1;
        }
    }
    return 0;
}

bool net_lwip_send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4, uint32_t port_idx)
{
    static struct raw_pcb *s_ping_pcb = NULL;
    static u16_t s_ping_seq = 0U;

    if ((port_idx >= s_port_count) || (((ip1 | ip2 | ip3 | ip4) == 0U))) {
        return false;
    }

    /* Lazily allocate raw ICMP PCB once */
    if (s_ping_pcb == NULL) {
        s_ping_pcb = raw_new(IP_PROTO_ICMP);
        if (s_ping_pcb == NULL) {
            return false;
        }
        raw_recv(s_ping_pcb, ping_recv_cb, NULL);
        (void)raw_bind(s_ping_pcb, IP_ADDR_ANY);
    }

    /* Bind source address to the selected port's IPv4 if one is assigned */
    struct netif *nif = &s_ports[port_idx].netif;
    if (!ip4_addr_isany(netif_ip4_addr(nif))) {
        ip_addr_t src_ip;
        ip_addr_copy_from_ip4(src_ip, *netif_ip4_addr(nif));
        (void)raw_bind(s_ping_pcb, &src_ip);
    } else {
        (void)raw_bind(s_ping_pcb, IP_ADDR_ANY);
    }

    const u16_t payload_len = 32U;
    const u16_t icmp_len = (u16_t)(sizeof(struct icmp_echo_hdr) + payload_len);
    struct pbuf *p = pbuf_alloc(PBUF_IP, icmp_len, PBUF_RAM);
    if (p == NULL) {
        return false;
    }

    struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)p->payload;
    ICMPH_TYPE_SET(iecho, ICMP_ECHO);
    ICMPH_CODE_SET(iecho, 0);
    iecho->chksum = 0;
    iecho->id = 0xAFAF;
    iecho->seqno = lwip_htons(++s_ping_seq);
    memset((char *)iecho + sizeof(struct icmp_echo_hdr), 'a', payload_len);
    iecho->chksum = inet_chksum(iecho, icmp_len);

    ip_addr_t target;
    IP4_ADDR(&target, ip1, ip2, ip3, ip4);

    char dbg[128];
    (void)snprintf(dbg, sizeof(dbg),
                   "\r\n[PING] Sending Echo Request to %u.%u.%u.%u via port %u (Seq: %u)\r\n",
                   ip1, ip2, ip3, ip4, (unsigned int)port_idx, (unsigned int)s_ping_seq);
    net_log(dbg);

    err_t err = raw_sendto(s_ping_pcb, p, &target);
    pbuf_free(p);
    return (err == ERR_OK);
}