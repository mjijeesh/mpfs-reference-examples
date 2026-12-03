/* net_tasks.c */
#include <stdio.h>
#include <string.h>
#include "mac_hw.h"
#include "net_tasks.h"
#include "app_shared.h"
#include "uart_cli.h"

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#include "lwip/tcpip.h"
#include "lwip/dhcp.h"
#include "lwip/pbuf.h"
#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/apps/httpd.h"

/* Maximum number of raw Ethernet frames buffered between ISR and eth_rx_task per port */
#define RX_QUEUE_SIZE     16U

/* Seconds to wait for a DHCP lease before falling back to the port's configured static IPv4 */
#define DHCP_FALLBACK_SEC 10U

/**
 * @brief Staging container for a single raw Ethernet frame captured in RX ISR context.
 *
 * Holds a byte copy of the DMA packet payload and its valid length in bytes so
 * `eth_rx_task` can pass it into lwIP without holding a MAC DMA descriptor.
 */
typedef struct {
    uint8_t  data[MAC_HW_PACKET_MAX]; /* Raw Ethernet frame buffer (header + payload) */
    uint32_t len;                     /* Valid frame length in bytes */
} raw_frame_t;

/**
 * @brief Per-port software, RTOS synchronization, and lwIP state.
 *
 * Encapsulates all mutable state for one network interface so multiple ports
 * (e.g., e0, e1) can run concurrently without shared single-port globals.
 */
typedef struct {
    uint32_t          idx;                  /* Zero-based port index matching hardware descriptor */
    struct netif      netif;                /* lwIP network interface control block for this port */
    SemaphoreHandle_t rx_sem;               /* Binary semaphore signaled from RX ISR to wake eth_rx_task */

    raw_frame_t       rx_raw_queue[RX_QUEUE_SIZE]; /* Lock-free SPSC ring buffer for ISR-to-task frames */
    volatile uint32_t rx_q_head;            /* Producer write index updated inside RX ISR */
    volatile uint32_t rx_q_tail;            /* Consumer read index updated inside eth_rx_task */

    volatile uint64_t tx_count;             /* Total TX completion events reported by hardware driver */
    volatile uint64_t rx_count;             /* Total valid RX frames received from hardware driver */

    bool              last_link_state;      /* Cached PHY link state (true = UP, false = DOWN) */
    bool              dhcp_requested;       /* True if DHCP discovery was initiated for this port */
    bool              dhcp_bound_reported;  /* True once a dynamic DHCP lease has been logged */
    bool              dhcp_fallback_active; /* True when static IP fallback is active (or DHCP disabled) */
    uint32_t          dhcp_timer_sec;       /* Elapsed seconds spent waiting for DHCP lease */

    uint8_t           static_ip[4];         /* Fallback/static IPv4 address (octets 0..3) */
    uint8_t           static_mask[4];       /* Fallback/static IPv4 subnet mask */
    uint8_t           static_gw[4];         /* Fallback/static IPv4 default gateway */
} net_port_t;

/* Array of per-port software contexts; upper bound of 32 supports future multi-port expansion */
static net_port_t s_ports[32];

/* Actual number of active ports initialized from the hardware layer */
static uint32_t s_port_count = 0U;

/**
 * @brief ISR-safe RX frame handler invoked by the hardware MAC layer.
 *
 * Increments the port's RX counter, copies the incoming frame into the per-port
 * SPSC ring buffer if space is available (dropping if full to protect ISR latency),
 * and gives `rx_sem` to wake `eth_rx_task`.
 */
static void on_rx_from_isr(uint32_t port_idx, const uint8_t *frame, uint32_t len, void *user_ctx)
{
    (void)user_ctx;
    if (port_idx >= s_port_count) {
        return;
    }

    net_port_t *p = &s_ports[port_idx];
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    p->rx_count++;
    uint32_t next = (p->rx_q_head + 1U) % RX_QUEUE_SIZE;
    if (next != p->rx_q_tail) {
        memcpy(p->rx_raw_queue[p->rx_q_head].data, frame, len);
        p->rx_raw_queue[p->rx_q_head].len = len;
        /* Memory barrier ensures frame data and length are visible before advancing head */
        __sync_synchronize();
        p->rx_q_head = next;
        if (p->rx_sem != NULL) {
            (void)xSemaphoreGiveFromISR(p->rx_sem, &xHigherPriorityTaskWoken);
        }
    }
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

/**
 * @brief ISR-safe TX completion callback invoked by the hardware MAC layer.
 *
 * Updates the per-port transmitted frame counter when hardware signals TX completion.
 */
static void on_tx_from_isr(uint32_t port_idx, void *user_ctx)
{
    (void)user_ctx;
    if (port_idx < s_port_count) {
        s_ports[port_idx].tx_count++;
    }
}

/**
 * @brief lwIP `linkoutput` callback that transmits a pbuf chain over a specific port.
 *
 * Copies the pbuf chain into a 16-byte aligned static staging buffer (safe for DMA
 * on RV64) and delegates actual ring slot selection and MAC submission to `mac_hw_send_frame`.
 */
static err_t lwip_mac_output(struct netif *netif, struct pbuf *p)
{
    net_port_t *port = (net_port_t *)netif->state;
    static uint8_t temp_buf[MAC_HW_TX_SLOT_SIZE] __attribute__((aligned(16)));

    if ((port == NULL) || (p == NULL) || (p->tot_len > MAC_HW_TX_SLOT_SIZE)) {
        return ERR_BUF;
    }

    u16_t len = pbuf_copy_partial(p, temp_buf, p->tot_len, 0U);
    return mac_hw_send_frame(port->idx, temp_buf, len) ? ERR_OK : ERR_MEM;
}

/**
 * @brief lwIP `netif` initialization callback for one port.
 *
 * Configures interface name (`e0`, `e1`, ...), ARP/Ethernet output hooks, MTU,
 * netif capability flags, and MAC address copied from the hardware descriptor.
 */
static err_t lwip_netif_init(struct netif *netif)
{
    net_port_t *port = (net_port_t *)netif->state;
    const char *if_name = mac_hw_if_name(port->idx);

    netif->name[0] = if_name[0];
    netif->name[1] = if_name[1];
    netif->output = etharp_output;
    netif->linkoutput = lwip_mac_output;
    netif->mtu = 1500U;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_LINK_UP;
    netif->hwaddr_len = 6U;
    mac_hw_copy_mac_addr(port->idx, netif->hwaddr);
    return ERR_OK;
}

/**
 * @brief Applies a port's stored static IPv4 address, netmask, and gateway to its `netif`.
 *
 * Used both at initial bring-up and when DHCP discovery times out (`DHCP_FALLBACK_SEC`).
 */
static void apply_port_static_ip(net_port_t *p)
{
    ip4_addr_t ipaddr, netmask, gw;
    IP4_ADDR(&ipaddr,  p->static_ip[0],   p->static_ip[1],   p->static_ip[2],   p->static_ip[3]);
    IP4_ADDR(&netmask, p->static_mask[0], p->static_mask[1], p->static_mask[2], p->static_mask[3]);
    IP4_ADDR(&gw,      p->static_gw[0],   p->static_gw[1],   p->static_gw[2],   p->static_gw[3]);
    netif_set_addr(&p->netif, &ipaddr, &netmask, &gw);
}

/**
 * @brief Spawns one FreeRTOS RX worker task (`ETH_RX_<i>`) per configured network port.
 *
 * Passes the port index via `pvParameters` so each task drains only its own port's
 * raw frame queue into lwIP.
 */
static void start_port_rx_tasks(void)
{
    char rx_task_name[configMAX_TASK_NAME_LEN];

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        (void)snprintf(rx_task_name, sizeof(rx_task_name), "ETH_RX_%u", (unsigned int)(i & 0xFFU));
        (void)xTaskCreate(eth_rx_task,
                          rx_task_name,
                          2048U,
                          (void *)(uintptr_t)i,
                          configMAX_PRIORITIES - 1,
                          NULL);
    }
}

/**
 * @brief Initializes software port contexts, hooks ISR callbacks, starts lwIP `tcpip_thread`,
 *        and creates per-port RX tasks.
 *
 * Assumes `low_level_init()` has already initialized the underlying MAC/PHY hardware.
 */
void net_lwip_init(void)
{
    s_port_count = mac_hw_port_count();
    if (s_port_count > 32U) {
        s_port_count = 32U;
    }

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        memset(&s_ports[i], 0, sizeof(s_ports[i]));
        s_ports[i].idx = i;
        s_ports[i].last_link_state = true;
        s_ports[i].rx_sem = xSemaphoreCreateBinary();
        configASSERT(s_ports[i].rx_sem != NULL);
        mac_hw_copy_static_ipv4(i, s_ports[i].static_ip,
                                s_ports[i].static_mask,
                                s_ports[i].static_gw);
    }

    mac_hw_set_callbacks(on_rx_from_isr, on_tx_from_isr, NULL);
    tcpip_init(tcpip_init_done_cb, NULL);
    start_port_rx_tasks();
}

/**
 * @brief Returns the total number of initialized network ports.
 */
uint32_t net_port_count(void)
{
    return s_port_count;
}

/**
 * @brief Returns the human-readable hardware/PHY label for port `idx`.
 */
const char *net_port_label(uint32_t idx)
{
    return mac_hw_label(idx);
}

/**
 * @brief Returns a pointer to the lwIP `netif` structure for port `idx`, or NULL if out of range.
 */
struct netif *net_port_get_netif(uint32_t idx)
{
    return (idx < s_port_count) ? &s_ports[idx].netif : NULL;
}

/**
 * @brief Returns the underlying MSS MAC instance pointer for port `idx`, or NULL if out of range.
 */
mss_mac_instance_t *net_port_get_mac(uint32_t idx)
{
    return mac_hw_get_mac_dev(idx);
}

/**
 * @brief Copies a snapshot of link, DHCP, and packet counter state for port `idx` into `out`.
 *
 * @return true if `idx` and `out` are valid, false otherwise.
 */
bool net_port_get_status(uint32_t idx, net_port_status_t *out)
{
    if ((idx >= s_port_count) || (out == NULL)) {
        return false;
    }
    const net_port_t *p = &s_ports[idx];
    out->link_up = p->last_link_state;
    out->dhcp_requested = p->dhcp_requested;
    out->dhcp_bound_reported = p->dhcp_bound_reported;
    out->dhcp_fallback_active = p->dhcp_fallback_active;
    out->dhcp_timer_sec = p->dhcp_timer_sec;
    out->tx_count = p->tx_count;
    out->rx_count = p->rx_count;
    return true;
}

/**
 * @brief Resets DHCP tracking state and restarts DHCP discovery on port `idx` when `LWIP_DHCP` is enabled.
 *
 * @return true if port `idx` is valid, false otherwise.
 */
bool net_port_trigger_dhcp(uint32_t idx)
{
    if (idx >= s_port_count) {
        return false;
    }
    net_port_t *p = &s_ports[idx];
    p->dhcp_timer_sec = 0U;
    p->dhcp_requested = true;
    p->dhcp_bound_reported = false;
    p->dhcp_fallback_active = false;
#if LWIP_DHCP
    dhcp_stop(&p->netif);
    dhcp_start(&p->netif);
#endif
    return true;
}

/**
 * @brief Sends an ARP request for IPv4 address `ip1.ip2.ip3.ip4` out of port `idx`.
 *
 * @return true if port `idx` is valid, false otherwise.
 */
bool net_port_send_arp(uint32_t idx, uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4)
{
    if (idx >= s_port_count) {
        return false;
    }
    ip4_addr_t target_ip;
    IP4_ADDR(&target_ip, ip1, ip2, ip3, ip4);
    etharp_request(&s_ports[idx].netif, &target_ip);
    return true;
}

/**
 * @brief lwIP initialization completion callback running inside `tcpip_thread`.
 *
 * Registers every configured `netif`, sets port 0 as the default route, brings interfaces
 * up with static IPv4 settings, optionally starts DHCP, starts HTTP and iPerf servers,
 * and prints initial status.
 */
void tcpip_init_done_cb(void *arg)
{
    (void)arg;
    char msg[160];

    log_msg("[STACK] lwIP tcpip_thread initialized. Registering netif(s)...\r\n");

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        net_port_t *p = &s_ports[i];
        const char *if_name = mac_hw_if_name(i);

        netif_add(&p->netif, IP4_ADDR_ANY4, IP4_ADDR_ANY4, IP4_ADDR_ANY4,
                  p, lwip_netif_init, tcpip_input);

        if (i == 0U) {
            netif_set_default(&p->netif);
        }

        apply_port_static_ip(p);
        netif_set_up(&p->netif);
        netif_set_link_up(&p->netif);

#if LWIP_DHCP
        (void)snprintf(msg, sizeof(msg), "[DHCP %c%c] Starting DHCP client (10s fallback)...\r\n",
                       if_name[0], if_name[1]);
        log_msg(msg);
        p->dhcp_timer_sec = 0U;
        p->dhcp_requested = true;
        p->dhcp_bound_reported = false;
        p->dhcp_fallback_active = false;
        (void)dhcp_start(&p->netif);
#else
        p->dhcp_requested = false;
        p->dhcp_fallback_active = true;
#endif
    }

    log_msg("[SERVICES] Starting HTTP Web Dashboard (Port 80)...\r\n");
    httpd_init();

    log_msg("[SERVICES] Starting iPerf Bandwidth Server (Port 5001)...\r\n");
    (void)lwiperf_start_tcp_server_default(my_iperf_report_cb, NULL);

    log_msg("[DEBUG] Network engine running. Stack and services active.\r\n");
    print_status();
}

/**
 * @brief Optional diagnostic packet inspector for ARP requests, ICMP echo requests, and HTTP SYN packets.
 *
 * Logs concise summaries to the dual UART/web log buffer only when `g_debug_monitor` is enabled.
 */
static void inspect_rx_packet(const net_port_t *p, const uint8_t *data, uint32_t len)
{
    char dbg_buf[144];
    const char *if_name = mac_hw_if_name(p->idx);

    if (!g_debug_monitor || (len < 14U)) {
        return;
    }

    uint16_t ethertype = (uint16_t)((data[12] << 8) | data[13]);
    if ((ethertype == 0x0806U) && (len >= 42U)) {
        uint16_t op = (uint16_t)((data[20] << 8) | data[21]);
        if ((op == 1U) && (data[38] == p->static_ip[0]) && (data[39] == p->static_ip[1])) {
            (void)snprintf(dbg_buf, sizeof(dbg_buf),
                           "\r\n[MONITOR %c%c] RX ARP Req for %u.%u.%u.%u\r\neth-cli> ",
                           if_name[0], if_name[1],
                           data[38], data[39], data[40], data[41]);
            log_msg(dbg_buf);
        }
    } else if ((ethertype == 0x0800U) && (len >= 38U)) {
        uint8_t proto = data[23];
        if ((proto == 1U) && (data[34] == 8U)) {
            (void)snprintf(dbg_buf, sizeof(dbg_buf),
                           "\r\n[MONITOR %c%c] RX Ping from %u.%u.%u.%u\r\neth-cli> ",
                           if_name[0], if_name[1],
                           data[26], data[27], data[28], data[29]);
            log_msg(dbg_buf);
        } else if ((proto == 6U) && (len >= 48U)) {
            uint16_t dport = (uint16_t)((data[36] << 8) | data[37]);
            if ((dport == 80U) && ((data[47] & 0x02U) != 0U)) {
                (void)snprintf(dbg_buf, sizeof(dbg_buf),
                               "\r\n[MONITOR %c%c] HTTP SYN from %u.%u.%u.%u\r\neth-cli> ",
                               if_name[0], if_name[1],
                               data[26], data[27], data[28], data[29]);
                log_msg(dbg_buf);
            }
        }
    }
}

/**
 * @brief Per-port FreeRTOS RX worker task that drains queued frames into lwIP.
 *
 * Waits on `rx_sem`, consumes frames from `rx_raw_queue`, optionally runs packet
 * inspection, allocates a `PBUF_POOL` pbuf, and submits it via `netif.input()`.
 */
void eth_rx_task(void *pvParameters)
{
    uint32_t idx = (uint32_t)(uintptr_t)pvParameters;
    if (idx >= s_port_count) {
        vTaskDelete(NULL);
    }

    net_port_t *p = &s_ports[idx];

    for (;;) {
        if (xSemaphoreTake(p->rx_sem, portMAX_DELAY) == pdTRUE) {
            while (p->rx_q_head != p->rx_q_tail) {
                uint32_t tail = p->rx_q_tail;
                uint32_t len = p->rx_raw_queue[tail].len;
                const uint8_t *data = p->rx_raw_queue[tail].data;

                inspect_rx_packet(p, data, len);

                struct pbuf *buf = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
                if (buf != NULL) {
                    if (pbuf_take(buf, data, (u16_t)len) == ERR_OK) {
                        if (p->netif.input(buf, &p->netif) != ERR_OK) {
                            pbuf_free(buf);
                        }
                    } else {
                        pbuf_free(buf);
                    }
                }

                /* Memory barrier ensures frame consumption completes before advancing tail */
                __sync_synchronize();
                p->rx_q_tail = (tail + 1U) % RX_QUEUE_SIZE;
            }
        }
    }
}

/**
 * @brief Polls PHY link state and manages DHCP lease/fallback timeout for a single port.
 *
 * Updates lwIP link-up/down notifications on transitions, restarts DHCP when a link
 * comes back up after being requested, and falls back to static IP after `DHCP_FALLBACK_SEC`.
 */
static void poll_port_link_and_dhcp(net_port_t *p)
{
    char dbg_buf[160];
    bool link_up = false;
    const char *if_name = mac_hw_if_name(p->idx);

    if (!mac_hw_get_link_status(p->idx, &link_up, NULL, NULL)) {
        return;
    }

    if (link_up && !p->last_link_state) {
        p->last_link_state = true;
        netif_set_link_up(&p->netif);
        (void)snprintf(dbg_buf, sizeof(dbg_buf), "\r\n[PHY %c%c] Link RESTORED.\r\neth-cli> ",
                       if_name[0], if_name[1]);
        log_msg(dbg_buf);
#if LWIP_DHCP
        if (p->dhcp_requested) {
            p->dhcp_timer_sec = 0U;
            p->dhcp_bound_reported = false;
            p->dhcp_fallback_active = false;
            dhcp_stop(&p->netif);
            dhcp_start(&p->netif);
        }
#endif
    } else if (!link_up && p->last_link_state) {
        p->last_link_state = false;
        netif_set_link_down(&p->netif);
        (void)snprintf(dbg_buf, sizeof(dbg_buf), "\r\n[PHY %c%c] Link LOST.\r\neth-cli> ",
                       if_name[0], if_name[1]);
        log_msg(dbg_buf);
    }

#if LWIP_DHCP
    if (p->dhcp_requested && !p->dhcp_bound_reported) {
        if (dhcp_supplied_address(&p->netif)) {
            p->dhcp_bound_reported = true;
            p->dhcp_fallback_active = false;
            (void)snprintf(dbg_buf, sizeof(dbg_buf), "\r\n[DHCP %c%c] Dynamic IP: %s\r\neth-cli> ",
                           if_name[0], if_name[1], ipaddr_ntoa(&p->netif.ip_addr));
            log_msg(dbg_buf);
        } else if (!p->dhcp_fallback_active) {
            p->dhcp_timer_sec++;
            if (p->dhcp_timer_sec >= DHCP_FALLBACK_SEC) {
                p->dhcp_fallback_active = true;
                dhcp_stop(&p->netif);
                apply_port_static_ip(p);

                (void)snprintf(dbg_buf, sizeof(dbg_buf),
                               "\r\n[DHCP %c%c] Timeout (%us). Static IP: %u.%u.%u.%u\r\neth-cli> ",
                               if_name[0], if_name[1],
                               (unsigned int)DHCP_FALLBACK_SEC,
                               p->static_ip[0], p->static_ip[1], p->static_ip[2], p->static_ip[3]);
                log_msg(dbg_buf);
            }
        }
    }
#endif
}


#include "lwip/raw.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/prot/icmp.h"

typedef struct {
    uint8_t ip[4];
} ping_req_t;

static u8_t web_ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr)
{
    (void)arg;
    (void)pcb;
    if (p->tot_len >= (20 + (int)sizeof(struct icmp_echo_hdr))) {
        struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)((u8_t *)p->payload + 20);
        if (ICMPH_TYPE(iecho) == ICMP_ER) {
            char buf[128];
            (void)snprintf(buf, sizeof(buf),
                           "\r\n[PING] Echo Reply from %s (Seq: %u)\r\n",
                           ipaddr_ntoa(addr), (unsigned int)lwip_ntohs(iecho->seqno));
            log_msg(buf);
            pbuf_free(p);
            return 1;
        }
    }
    return 0;
}

static void send_ping_on_tcpip_thread(void *ctx)
{
    ping_req_t *req = (ping_req_t *)ctx;
    static struct raw_pcb *s_ping_pcb = NULL;
    static u16_t s_ping_seq = 0U;

    if (req == NULL) {
        return;
    }

    if (s_ping_pcb == NULL) {
        s_ping_pcb = raw_new(IP_PROTO_ICMP);
        if (s_ping_pcb == NULL) {
            mem_free(req);
            return;
        }
        raw_recv(s_ping_pcb, web_ping_recv_cb, NULL);
        (void)raw_bind(s_ping_pcb, IP_ADDR_ANY);
    }

    ip_addr_t target;
    IP4_ADDR(&target, req->ip[0], req->ip[1], req->ip[2], req->ip[3]);

    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)(sizeof(struct icmp_echo_hdr) + 32U), PBUF_RAM);
    if (p != NULL) {
        struct icmp_echo_hdr *iecho = (struct icmp_echo_hdr *)p->payload;
        ICMPH_TYPE_SET(iecho, ICMP_ECHO);
        ICMPH_CODE_SET(iecho, 0);
        iecho->chksum = 0;
        iecho->id = 0xAFAF;
        iecho->seqno = lwip_htons(++s_ping_seq);
        memset((char *)iecho + sizeof(struct icmp_echo_hdr), 'a', 32U);
        iecho->chksum = inet_chksum(iecho, p->len);

        char dbg[128];
        (void)snprintf(dbg, sizeof(dbg),
                       "\r\n[PING] Sending Echo Request to %u.%u.%u.%u (Seq: %u)\r\n",
                       req->ip[0], req->ip[1], req->ip[2], req->ip[3], (unsigned int)s_ping_seq);
        log_msg(dbg);

        (void)raw_sendto(s_ping_pcb, p, &target);
        pbuf_free(p);
    }

    mem_free(req);
}

bool net_port_send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4)
{
    ping_req_t *req = (ping_req_t *)mem_malloc(sizeof(ping_req_t));
    if (req == NULL) {
        return false;
    }
    req->ip[0] = ip1;
    req->ip[1] = ip2;
    req->ip[2] = ip3;
    req->ip[3] = ip4;

    if (tcpip_callback(send_ping_on_tcpip_thread, req) != ERR_OK) {
        mem_free(req);
        return false;
    }
    return true;
}



/**
 * @brief Periodic 1-second FreeRTOS supervisor task that monitors PHY links and DHCP state
 *        across all configured ports.
 */
void phy_monitor_task(void *pvParameters)
{
    (void)pvParameters;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        for (uint32_t i = 0U; i < s_port_count; ++i) {
            poll_port_link_and_dhcp(&s_ports[i]);
        }
    }
}


/**
 * @brief Returns the lwIP `netif` that matches the given source IPv4 address, or NULL if none.
 *
 * Used by lwIP to select the correct outgoing interface for a given source IP.
 */

 /*

struct netif *net_port_route_src(const ip4_addr_t *src, const ip4_addr_t *dest)
{
    (void)dest;

    if ((src == NULL) || ip4_addr_isany(src)) {
        return NULL;
    }

    for (uint32_t i = 0U; i < s_port_count; ++i) {
        struct netif *nif = &s_ports[i].netif;
        if (netif_is_up(nif) && netif_is_link_up(nif) &&
            !ip4_addr_isany(netif_ip4_addr(nif)) &&
            ip4_addr_cmp(src, netif_ip4_addr(nif))) {
            return nif;
        }
    }

    return NULL;
}
*/