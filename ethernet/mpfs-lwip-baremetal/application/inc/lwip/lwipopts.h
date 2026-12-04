/* lwipopts.h - lwIP configuration for bare-metal PolarFire SoC (NO_SYS=1) */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H

/* Bare-metal NO_SYS superloop (single-threaded polling without an RTOS) */
#define NO_SYS                          1
#define SYS_LIGHTWEIGHT_PROT            0

/* Heap & memory pool sizing scaled to L2-LIM SRAM vs DDR */
#define MEM_ALIGNMENT                   8       /* 8-byte alignment for RISC-V/DMA buffers */
#if defined(MEM_TARGET_LIM)
/* Compact allocation profile for tightly constrained L2-LIM memory targets */
#define MEM_SIZE                        (20 * 1024) /* lwIP internal heap size (bytes) */
#define MEMP_NUM_PBUF                   16          /* Pool pbuf descriptors */
#define MEMP_NUM_UDP_PCB                6           /* Concurrent UDP protocol control blocks */
#define MEMP_NUM_TCP_PCB                8           /* Concurrent TCP protocol control blocks */
#define MEMP_NUM_TCP_SEG                16          /* Queued/in-flight TCP segments */
#define MEMP_NUM_SYS_TIMEOUT            12          /* Active software timers (ARP, DHCP, TCP) */
#define PBUF_POOL_SIZE                  8           /* Packet buffers in RX/TX pool */
#else
/* Larger allocation profile for DDR builds supporting dual ports and concurrent HTTP/TFTP */
#define MEM_SIZE                        (128 * 1024)/* lwIP internal heap size (bytes) */
#define MEMP_NUM_PBUF                   32          /* Pool pbuf descriptors */
#define MEMP_NUM_UDP_PCB                8           /* Concurrent UDP protocol control blocks */
#define MEMP_NUM_TCP_PCB                16          /* Concurrent TCP protocol control blocks */
#define MEMP_NUM_TCP_SEG                32          /* Queued/in-flight TCP segments */
#define MEMP_NUM_SYS_TIMEOUT            16          /* Active software timers (ARP, DHCP, TCP) */
#define PBUF_POOL_SIZE                  32          /* Packet buffers in RX/TX pool */
#endif
#define PBUF_POOL_BUFSIZE               1536    /* Individual pbuf buffer size (covers full Ethernet MTU + headers) */

/* IPv4, Ethernet, and transport/application protocols */
#define LWIP_ARP                        1       /* Address Resolution Protocol for IPv4-to-MAC mapping */
#define LWIP_ETHERNET                   1       /* Ethernet frame framing and link-layer support */
#define LWIP_ICMP                       1       /* ICMP support (ping echo replies / error reporting) */
#define LWIP_RAW                        1       /* Raw IP PCB support (used by CLI ping command) */
#define LWIP_DHCP                       1       /* Dynamic Host Configuration Protocol client */
#define LWIP_UDP                        1       /* User Datagram Protocol (used by DHCP and TFTP) */
#define LWIP_TCP                        1       /* Transmission Control Protocol (used by HTTP server) */
#define LWIP_IGMP                       0       /* Disable IGMP multicast group management */
#define LWIP_DNS                        0       /* Disable DNS resolver */
#define TCP_MSS                         1460    /* Maximum Segment Size for 1500-byte Ethernet MTU */
#define TCP_WND                         (4 * TCP_MSS)     /* Per-connection TCP receive window (bytes) */
#define TCP_SND_BUF                     (4 * TCP_MSS)     /* Per-connection TCP send buffer (bytes) */

/* Callback/raw API mode (no sequential netconn/socket APIs or stats overhead in NO_SYS=1) */
#define LWIP_NETCONN                    0
#define LWIP_SOCKET                     0
#define LWIP_STATS                      0
#define LWIP_NETIF_STATUS_CALLBACK      1       /* Notify on interface up/down or IP address changes */
#define LWIP_NETIF_LINK_CALLBACK        1       /* Notify on PHY link-up / link-down transitions */

/* Built-in HTTP & TFTP server applications */
#define LWIP_HTTPD                      1       /* Enable lwIP HTTP server (TCP port 80) */
#define LWIP_HTTPD_CGI                  1       /* Enable CGI command handling in httpd */
#define LWIP_HTTPD_SSI                  0       /* Disable Server-Side Includes */
#define HTTPD_USE_CUSTOM_FSDATA         1       /* Use custom filesystem / fsdata integration */
#define TFTP_MAX_FILENAME_LEN           64      /* Max filename length accepted by TFTP server */

/* Source-based IPv4 routing: ensure replies exit the interface owning src IP */
struct netif;
struct ip4_addr;
struct netif *net_port_route_src(const struct ip4_addr *src, const struct ip4_addr *dest);
#define LWIP_HOOK_IP4_ROUTE_SRC(src, dest) net_port_route_src((src), (dest))

#endif /* LWIPOPTS_H */