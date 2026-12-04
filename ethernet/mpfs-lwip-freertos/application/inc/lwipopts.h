#ifndef LWIP_LWIPOPTS_H
#define LWIP_LWIPOPTS_H

#include <stdint.h>
#include <sys/types.h>

/* Include FreeRTOS headers so `configMAX_PRIORITIES` is defined before setting thread priorities */
#include "FreeRTOS.h"

/* Use custom dynamic HTML/filesystem callbacks (`fs_open`, etc.) in `web_dashboard.c` */
#define HTTPD_USE_CUSTOM_FSDATA   1

/* Tell lwIP that `ssize_t` is already provided by system/newlib headers */
#define LWIP_TYPEDEF_SSIZE_T    1

/* 0 = OS mode (`tcpip_thread` + FreeRTOS sync); 1 = bare-metal / polled mode */
#define NO_SYS                  0

/* Enable lightweight critical-section protection around lwIP memory pools/queues */
#define SYS_LIGHTWEIGHT_PROT    1

/* Enforce 8-byte (64-bit) alignment for lwIP internal memory allocations on RV64 */
#define MEM_ALIGNMENT           8

/* Extra bytes prepended to Ethernet frames before payload (0 = none) */
#define ETH_PAD_SIZE            0

/* 0 = disallow unaligned memory accesses to avoid RISC-V alignment faults/emulation overhead */
#define LWIP_UNALIGNED_OK       0

/* --------------------------------------------------------------------------
 * FreeRTOS Core Thread & Mailbox Settings
 * -------------------------------------------------------------------------- */

/* Name assigned to the main lwIP stack thread */
#define TCPIP_THREAD_NAME       "tcpip_thread"

/* Stack size (in bytes) for `tcpip_thread` to handle protocol processing and HTML formatting */
#define TCPIP_THREAD_STACKSIZE  4096

/* Priority of `tcpip_thread` relative to `configMAX_PRIORITIES` */
#define TCPIP_THREAD_PRIO       (configMAX_PRIORITIES - 2)

/* Depth of the incoming message mailbox queue feeding `tcpip_thread` */
#define TCPIP_MBOX_SIZE         32

/* Receive mailbox depths for RAW (e.g., ICMP ping), UDP, TCP, and TCP listen accept queues */
#define DEFAULT_RAW_RECVMBOX_SIZE  16
#define DEFAULT_UDP_RECVMBOX_SIZE  16
#define DEFAULT_TCP_RECVMBOX_SIZE  16
#define DEFAULT_ACCEPTMBOX_SIZE    16

/* --------------------------------------------------------------------------
 * Core Protocol Stack Features
 * -------------------------------------------------------------------------- */

#define LWIP_ARP                1 /* Enable IPv4-to-Ethernet ARP resolution */
#define LWIP_ETHERNET           1 /* Enable Ethernet link-layer framing */
#define LWIP_ICMP               1 /* Enable ICMP (ping echo request/reply) */
#define LWIP_RAW                1 /* Enable RAW IP PCBs (used by ICMP ping) */
#define LWIP_IP4                1 /* Enable IPv4 routing, addressing, and fragmentation/reassembly */
#define LWIP_UDP                1 /* Enable UDP transport protocol */
#define LWIP_TCP                1 /* Enable TCP transport protocol (HTTP, iPerf) */

/* --------------------------------------------------------------------------
 * Memory Pool & Packet Buffer Sizing
 * -------------------------------------------------------------------------- */

/* Size (in bytes) of lwIP's internal heap (`MEM_LIBC_MALLOC` is not forced on) for PCBs/structs */
#define MEM_SIZE                (32 * 1024)

/* Number of `PBUF_POOL` buffers available for incoming RX packets */
#define PBUF_POOL_SIZE          32

/* Byte size of each `PBUF_POOL` buffer (sized for full Ethernet frames + headroom) */
#define PBUF_POOL_BUFSIZE       1536

/* --------------------------------------------------------------------------
 * OS APIs & Web/Network Services
 * -------------------------------------------------------------------------- */

#define LWIP_NETCONN            1 /* Enable sequential netconn API */
#define LWIP_SOCKET             1 /* Enable BSD-style socket API */
#define LWIP_TIMEVAL_PRIVATE    0 /* Use `struct timeval` from system headers rather than lwIP's */

#define LWIP_HTTPD              1 /* Enable built-in lwIP HTTP server */
#define LWIP_HTTPD_SSI          1 /* Enable Server-Side Include support in httpd */
#define LWIP_HTTPD_CGI          1 /* Enable Common Gateway Interface support in httpd */

/* --------------------------------------------------------------------------
 * Checksums & DHCP Client
 * -------------------------------------------------------------------------- */

/* Compute and validate IPv4, UDP, TCP, and ICMP checksums in software */
#define CHECKSUM_GEN_IP         1
#define CHECKSUM_GEN_UDP        1
#define CHECKSUM_GEN_TCP        1
#define CHECKSUM_GEN_ICMP       1
#define CHECKSUM_CHECK_IP       1
#define CHECKSUM_CHECK_UDP      1
#define CHECKSUM_CHECK_TCP      1
#define CHECKSUM_CHECK_ICMP     1

/* Enable dynamic IPv4 lease acquisition via DHCP client on `netif`s */
#define LWIP_DHCP               1

/* --------------------------------------------------------------------------
 * Custom Routing Hook for Dual-Port Same-Subnet Operation
 * -------------------------------------------------------------------------- */

/* Forward declarations needed so the hook macro can reference lwIP IPv4/netif types */
struct netif;
struct ip4_addr;
struct netif *net_port_route_src(const struct ip4_addr *src, const struct ip4_addr *dest);

/* Route outbound IPv4 traffic using the interface matching `src` when multiple ports share a subnet */
#define LWIP_HOOK_IP4_ROUTE_SRC(src, dest) net_port_route_src((src), (dest))

#endif /* LWIP_LWIPOPTS_H */
