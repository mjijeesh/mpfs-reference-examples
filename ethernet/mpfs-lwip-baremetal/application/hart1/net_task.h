/* net_task.h */
#ifndef NET_TASK_H
#define NET_TASK_H

#include <stdint.h>
#include <stdbool.h>
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"

/**
 * @brief Initializes lwIP (`NO_SYS=1`), registers all MAC `netif` ports, and starts DHCP when link is up.
 */
void net_lwip_init(void);

/**
 * @brief Polls lwIP timers, drains queued RX frames into `netif->input`, and tracks link/DHCP state.
 */
void net_lwip_poll(void);

/**
 * @brief Prints link, MAC, IPv4 configuration, and RX/TX packet counters for all network ports.
 */
void net_lwip_print_status(void);

/**
 * @brief Restarts DHCP discovery on a port (or applies static fallback if DHCP is disabled).
 *
 * @param idx Zero-based network port index.
 * @return `true` if `idx` is valid, `false` otherwise.
 */
bool net_lwip_trigger_dhcp(uint32_t idx);

/**
 * @brief Sends a 32-byte ICMP Echo Request to an IPv4 address using the selected port's source IP.
 *
 * @param ip1      First IPv4 octet.
 * @param ip2      Second IPv4 octet.
 * @param ip3      Third IPv4 octet.
 * @param ip4      Fourth IPv4 octet.
 * @param port_idx Zero-based network port index.
 * @return `true` if the ICMP packet was queued/sent successfully, `false` otherwise.
 */
bool net_lwip_send_ping(uint8_t ip1, uint8_t ip2, uint8_t ip3, uint8_t ip4, uint32_t port_idx);

/**
 * @brief Selects an active `netif` matching `src` IPv4 address for multi-port source routing.
 *
 * @param src  Source IPv4 address.
 * @param dest Destination IPv4 address (unused).
 * @return Matching `struct netif *`, or `NULL` if no active interface matches.
 */
struct netif *net_port_route_src(const ip4_addr_t *src, const ip4_addr_t *dest);

/**
 * @brief Returns the `struct netif *` associated with `idx`, or `NULL` if out of range.
 *
 * @param idx Zero-based network port index.
 * @return Pointer to `struct netif`, or `NULL`.
 */
struct netif *net_lwip_get_netif(uint32_t idx);

#endif /* NET_TASK_H */