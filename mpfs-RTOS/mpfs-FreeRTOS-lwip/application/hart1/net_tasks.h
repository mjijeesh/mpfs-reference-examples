/* net_tasks.h */
#ifndef NET_TASKS_H
#define NET_TASKS_H

#include <stdint.h>
#include <stdbool.h>
#include "lwip/opt.h"
#include "lwip/netif.h"
#include "mac_hw.h"

/**
 * @brief Snapshot of link, DHCP state machine, and packet counter state for a port.
 */
typedef struct {
    bool     link_up;              /* Cached PHY link state (true = UP, false = DOWN) */
    bool     dhcp_requested;       /* True if DHCP discovery was started on this port */
    bool     dhcp_bound_reported;  /* True once a dynamic DHCP lease has been logged */
    bool     dhcp_fallback_active; /* True when static IP fallback is active (or DHCP disabled) */
    uint32_t dhcp_timer_sec;       /* Elapsed seconds spent waiting for a DHCP lease */
    uint64_t tx_count;             /* Total transmitted frames reported by hardware */
    uint64_t rx_count;             /* Total received frames reported by hardware */
} net_port_status_t;

/* Port metadata and runtime query APIs */
uint32_t net_port_count(void);
const char *net_port_label(uint32_t idx);
struct netif *net_port_get_netif(uint32_t idx);
mss_mac_instance_t *net_port_get_mac(uint32_t idx);
bool net_port_get_status(uint32_t idx, net_port_status_t *out);

/* Outbound network action APIs */
bool net_port_send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4);
bool net_port_trigger_dhcp(uint32_t idx);
bool net_port_send_arp(uint32_t idx, uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4);

/* Source-IP routing hook used by lwIP when multiple interfaces share a subnet */
struct netif *net_port_route_src(const ip4_addr_t *src, const ip4_addr_t *dest);

/* lwIP and FreeRTOS task initialization and worker entry points */
void net_lwip_init(void);
void tcpip_init_done_cb(void *arg);
void eth_rx_task(void *pvParameters);
void phy_monitor_task(void *pvParameters);

#endif /* NET_TASKS_H */