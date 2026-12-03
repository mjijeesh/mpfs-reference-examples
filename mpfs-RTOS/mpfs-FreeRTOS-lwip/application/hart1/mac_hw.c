/* mac_hw.c */
#include <stdio.h>
#include <string.h>
#include "mac_hw.h"
#include "app_shared.h"
#include "drivers/mss/mss_ethernet_mac/phy.h"

/* Minimum Ethernet frame length on the wire excluding FCS (14-byte header + 46-byte payload) */
#define MAC_HW_ETH_MIN_LEN    60U

/* Number of rotating TX DMA staging buffer slots maintained per port */
#define MAC_HW_TX_RING_SLOTS  8U

/* PolarFire SoC GEM0 and GEM1 APB/AHB register base addresses */
#define MAC_HW_GEM0_BASE_ADDR 0x20110000UL
#define MAC_HW_GEM1_BASE_ADDR 0x20112000UL

/**
 * @brief Static board/hardware descriptor for a single Ethernet MAC port.
 *
 * Populated from `NET_PORT_LIST` (or the single-port `APP_*` fallback) so
 * multi-port boards can describe multiple MACs, PHYs, IRQs, and static IPs uniformly.
 */
typedef struct {
    const char          if_name[2];         /* Short interface prefix, e.g., {'e', '0'} */
    const char         *label;              /* Human-readable PHY/board port description */
    mss_mac_instance_t *mac_dev;            /* PolarFire MSS MAC driver instance pointer */
    mss_mac_instance_t *mdio_mac;           /* MAC instance driving MDIO management bus (may equal mac_dev) */
    PLIC_IRQn_Type      irqn;               /* PLIC interrupt ID for this MAC port */
    uint8_t             phy_addr;           /* External PHY MDIO address */
    uint8_t             pcs_phy_addr;       /* SGMII/TBI PCS MDIO address */
    uint8_t             phy_type;           /* MSS MAC PHY type selector */
    uint32_t            phy_flags;          /* PHY-specific initialization flags */
    uint32_t            interface_type;     /* MAC-to-PHY interface mode (e.g., TBI/SGMII/GMII) */
    __typeof__(((mss_mac_cfg_t *)0)->phy_init)              phy_init;              /* PHY initialization callback */
    __typeof__(((mss_mac_cfg_t *)0)->phy_set_link_speed)    phy_set_link_speed;    /* Link speed setter callback */
    __typeof__(((mss_mac_cfg_t *)0)->phy_autonegotiate)     phy_autonegotiate;     /* PHY auto-negotiation callback */
    __typeof__(((mss_mac_cfg_t *)0)->phy_mac_autonegotiate) phy_mac_autonegotiate; /* MAC/PCS auto-negotiation callback */
    __typeof__(((mss_mac_cfg_t *)0)->phy_get_link_status)   phy_get_link_status;   /* PHY link status query callback */
    uint8_t             mac_addr[6];        /* Configured 48-bit station MAC address */
    uint8_t             static_ip[4];       /* Default/fallback static IPv4 address */
    uint8_t             static_mask[4];     /* Default/fallback static IPv4 subnet mask */
    uint8_t             static_gw[4];       /* Default/fallback static IPv4 default gateway */
} mac_hw_desc_t;

/* Fallback single-port descriptor when a board defines APP_* macros instead of NET_PORT_LIST */
#ifndef NET_PORT_LIST
#ifndef APP_MDIO_MAC
#define APP_MDIO_MAC NULL
#endif
#define NET_PORT_LIST                                               \
    {                                                               \
        .if_name               = { 'e', '0' },                      \
        .label                 = APP_PHY_NAME,                      \
        .mac_dev               = APP_MAC,                           \
        .mdio_mac              = APP_MDIO_MAC,                      \
        .irqn                  = APP_MAC_IRQn,                      \
        .phy_addr              = APP_PHY_ADDR,                      \
        .pcs_phy_addr          = APP_PCS_PHY_ADDR,                  \
        .phy_type              = APP_PHY_TYPE,                      \
        .phy_flags             = APP_PHY_FLAGS,                     \
        .interface_type        = APP_PHY_INTERFACE,                 \
        .phy_init              = APP_PHY_INIT,                      \
        .phy_set_link_speed    = APP_PHY_SET_LINK_SPEED,            \
        .phy_autonegotiate     = APP_PHY_AUTONEGOTIATE,             \
        .phy_mac_autonegotiate = APP_PHY_MAC_AUTONEGOTIATE,         \
        .phy_get_link_status   = APP_PHY_GET_LINK_STATUS,           \
        .mac_addr              = APP_MAC_ADDR,                      \
        .static_ip             = APP_STATIC_IP,                     \
        .static_mask           = APP_STATIC_NETMASK,                \
        .static_gw             = APP_STATIC_GW,                     \
    }
#endif

/**
 * @brief Runtime DMA buffers and MAC configuration state for one hardware port.
 *
 * Buffers are 16-byte aligned to satisfy RV64 DMA descriptor/buffer alignment rules.
 */
typedef struct {
    uint32_t             port_idx;          /* Zero-based port index in `s_hw_ports` */
    const mac_hw_desc_t *desc;              /* Pointer to constant board descriptor in `s_hw_descs` */
    mss_mac_cfg_t        mac_cfg;           /* MSS MAC configuration passed to `MSS_MAC_init()` */
    uint8_t              rx_buf[MSS_MAC_RX_RING_SIZE][MSS_MAC_MAX_RX_BUF_SIZE] __attribute__((aligned(16))); /* Pre-posted RX DMA ring buffers */
    uint8_t              tx_buf[MAC_HW_TX_RING_SLOTS][MAC_HW_TX_SLOT_SIZE] __attribute__((aligned(16)));      /* Rotating TX DMA staging buffers */
    volatile uint32_t    tx_ring_head;      /* Index of next TX staging buffer slot to use */
} mac_hw_port_state_t;

/* Constant table of all hardware Ethernet ports compiled for the target board */
static const mac_hw_desc_t s_hw_descs[] = {
    NET_PORT_LIST
};

/* Compile-time count of hardware Ethernet ports in `s_hw_descs` */
#define MAC_HW_PORT_COUNT ((uint32_t)(sizeof(s_hw_descs) / sizeof(s_hw_descs[0])))

/* Runtime hardware state array indexed by port number */
static mac_hw_port_state_t s_hw_ports[MAC_HW_PORT_COUNT];

/* Upper-layer callback invoked when an RX frame arrives in ISR context */
static mac_hw_rx_notify_fn s_rx_notify_cb = NULL;

/* Upper-layer callback invoked when a TX frame completes in ISR context */
static mac_hw_tx_notify_fn s_tx_notify_cb = NULL;

/* Opaque user context forwarded to `s_rx_notify_cb` and `s_tx_notify_cb` */
static void *s_notify_ctx = NULL;

/**
 * @brief Resolves an MSS MAC instance pointer back to its `mac_hw_port_state_t` entry.
 *
 * @param p_mac Pointer to an `mss_mac_instance_t` (e.g., `&g_mac0` or `&g_mac1`).
 * @return Matching `mac_hw_port_state_t` pointer, or `NULL` if not found.
 */
static mac_hw_port_state_t *mac_hw_find_by_mac(const void *p_mac)
{
    if (p_mac == NULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < MAC_HW_PORT_COUNT; ++i) {
        if ((s_hw_ports[i].desc != NULL) && ((const void *)s_hw_ports[i].desc->mac_dev == p_mac)) {
            return &s_hw_ports[i];
        }
    }
    return NULL;
}

/**
 * @brief Low-level MSS MAC RX interrupt callback.
 *
 * Looks up the port state for `this_mac`, forwards valid frames to `s_rx_notify_cb`,
 * and re-arms the same DMA buffer in the hardware RX ring.
 *
 * @param this_mac      MSS MAC instance that received the packet.
 * @param queue_no      MAC queue index (queue 0 used here).
 * @param p_rx_packet   Pointer to received frame buffer in DMA ring.
 * @param pckt_length   Length of received packet in bytes.
 * @param cdesc         Hardware RX descriptor (unused).
 * @param caller_info   Driver caller context (unused).
 */
static void mac_hw_rx_isr_cb(void *this_mac, uint32_t queue_no, uint8_t *p_rx_packet,
                             uint32_t pckt_length, mss_mac_rx_desc_t *cdesc,
                             void *caller_info)
{
    (void)queue_no;
    (void)cdesc;
    (void)caller_info;

    mac_hw_port_state_t *st = mac_hw_find_by_mac(this_mac);
    if ((st != NULL) && (s_rx_notify_cb != NULL) &&
        (p_rx_packet != NULL) && (pckt_length > 0U) && (pckt_length <= MAC_HW_PACKET_MAX)) {
        s_rx_notify_cb(st->port_idx, p_rx_packet, pckt_length, s_notify_ctx);
    }

    /* Re-post the buffer to the RX descriptor ring with interrupts enabled */
    (void)MSS_MAC_receive_pkt((mss_mac_instance_t *)this_mac, 0U, p_rx_packet, 0U, 1);
}

/**
 * @brief Low-level MSS MAC TX completion interrupt callback.
 *
 * Maps `this_mac` back to its port index and notifies `s_tx_notify_cb`.
 *
 * @param this_mac    MSS MAC instance that completed transmission.
 * @param queue_no    MAC queue index (unused).
 * @param cdesc       Hardware TX descriptor (unused).
 * @param caller_info Driver caller context (unused).
 */
static void mac_hw_tx_isr_cb(void *this_mac, uint32_t queue_no,
                             mss_mac_tx_desc_t *cdesc, void *caller_info)
{
    (void)queue_no;
    (void)cdesc;
    (void)caller_info;

    mac_hw_port_state_t *st = mac_hw_find_by_mac(this_mac);
    if ((st != NULL) && (s_tx_notify_cb != NULL)) {
        s_tx_notify_cb(st->port_idx, s_notify_ctx);
    }
}

/**
 * @brief Returns the number of hardware Ethernet ports configured for this board.
 *
 * @return Number of entries in `s_hw_descs`.
 */
uint32_t mac_hw_port_count(void)
{
    return MAC_HW_PORT_COUNT;
}

/**
 * @brief Returns the two-character interface prefix (e.g., `"e0"`) for `port_idx`.
 *
 * @param port_idx Zero-based hardware port index.
 * @return Pointer to two-character interface name, or `"e0"` if `port_idx` is out of range.
 */
const char *mac_hw_if_name(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].if_name : "e0";
}

/**
 * @brief Returns the human-readable PHY/board port label for `port_idx`.
 *
 * @param port_idx Zero-based hardware port index.
 * @return Port label string, or `"MAC"` if out of range or unset.
 */
const char *mac_hw_label(uint32_t port_idx)
{
    if ((port_idx >= MAC_HW_PORT_COUNT) || (s_hw_descs[port_idx].label == NULL)) {
        return "MAC";
    }
    return s_hw_descs[port_idx].label;
}

/**
 * @brief Returns the PLIC interrupt number associated with `port_idx`.
 *
 * @param port_idx Zero-based hardware port index.
 * @return PLIC IRQ number, or `0` if `port_idx` is out of range.
 */
PLIC_IRQn_Type mac_hw_irqn(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].irqn : (PLIC_IRQn_Type)0;
}

/**
 * @brief Returns the `mss_mac_instance_t` pointer for `port_idx`.
 *
 * @param port_idx Zero-based hardware port index.
 * @return MAC instance pointer, or `NULL` if `port_idx` is out of range.
 */
mss_mac_instance_t *mac_hw_get_mac_dev(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].mac_dev : NULL;
}

/**
 * @brief Copies the 6-byte station MAC address for `port_idx` into `dst`.
 *
 * @param port_idx Zero-based hardware port index.
 * @param dst      Destination buffer of at least 6 bytes.
 */
void mac_hw_copy_mac_addr(uint32_t port_idx, uint8_t dst[6])
{
    if ((port_idx < MAC_HW_PORT_COUNT) && (dst != NULL)) {
        memcpy(dst, s_hw_descs[port_idx].mac_addr, 6U);
    }
}

/**
 * @brief Copies the configured fallback static IPv4 address, netmask, and gateway for `port_idx`.
 *
 * @param port_idx Zero-based hardware port index.
 * @param ip       Optional 4-byte output buffer for static IPv4 address.
 * @param mask     Optional 4-byte output buffer for static IPv4 subnet mask.
 * @param gw       Optional 4-byte output buffer for static IPv4 default gateway.
 */
void mac_hw_copy_static_ipv4(uint32_t port_idx, uint8_t ip[4], uint8_t mask[4], uint8_t gw[4])
{
    if (port_idx >= MAC_HW_PORT_COUNT) {
        return;
    }
    if (ip != NULL) {
        memcpy(ip, s_hw_descs[port_idx].static_ip, 4U);
    }
    if (mask != NULL) {
        memcpy(mask, s_hw_descs[port_idx].static_mask, 4U);
    }
    if (gw != NULL) {
        memcpy(gw, s_hw_descs[port_idx].static_gw, 4U);
    }
}

/**
 * @brief Registers upper-layer callbacks for RX frame arrival and TX completion.
 *
 * @param rx_cb    Callback invoked on received frames.
 * @param tx_cb    Callback invoked on TX completion.
 * @param user_ctx Opaque pointer passed back to both callbacks.
 */
void mac_hw_set_callbacks(mac_hw_rx_notify_fn rx_cb, mac_hw_tx_notify_fn tx_cb, void *user_ctx)
{
    s_rx_notify_cb = rx_cb;
    s_tx_notify_cb = tx_cb;
    s_notify_ctx = user_ctx;
}

/**
 * @brief Ensures `mac_base` and `GEM_MAN_PORT_EN` are enabled on the MAC driving MDIO.
 *
 * On the PolarFire SoC Icicle Kit, Port J1 (`GEM0`) routes MDIO management through
 * `g_mac1` (`GEM1` at `0x20112000UL`). Enabling `GEM_MAN_PORT_EN` on the MDIO controller
 * before `MSS_MAC_init()` prevents PHY/PCS MDIO transactions from stalling.
 *
 * @param mdio_mac MAC instance responsible for MDIO management (may be `NULL`).
 */
static void mac_hw_prepare_mdio_controller(mss_mac_instance_t *mdio_mac)
{
    if (mdio_mac == NULL) {
        return;
    }

    if (mdio_mac == &g_mac1) {
        if (g_mac1.mac_base == NULL) {
            g_mac1.mac_base = (MAC_TypeDef *)MAC_HW_GEM1_BASE_ADDR;
        }
        g_mac1.mac_base->NETWORK_CONTROL |= GEM_MAN_PORT_EN;
    } else if (mdio_mac == &g_mac0) {
        if (g_mac0.mac_base == NULL) {
            g_mac0.mac_base = (MAC_TypeDef *)MAC_HW_GEM0_BASE_ADDR;
        }
        g_mac0.mac_base->NETWORK_CONTROL |= GEM_MAN_PORT_EN;
    } else if (mdio_mac->mac_base != NULL) {
        mdio_mac->mac_base->NETWORK_CONTROL |= GEM_MAN_PORT_EN;
    }
}

/**
 * @brief Initializes one MSS MAC instance, its PHY/MDIO configuration, ISR hooks, and RX DMA ring.
 *
 * @param st Pointer to runtime port state to initialize.
 */
static void mac_hw_init_port(mac_hw_port_state_t *st)
{
    char msg[192];                  /* Temporary formatted log buffer */
    const mac_hw_desc_t *hw = st->desc; /* Constant hardware descriptor for this port */
    mss_mac_instance_t *mac = hw->mac_dev; /* Target MAC driver instance */

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] Initializing %s...\r\n",
                   hw->if_name[0], hw->if_name[1], hw->label);
    log_msg(msg);

    /* Ensure MDIO management port is enabled before PHY/PCS init runs */
    mac_hw_prepare_mdio_controller(hw->mdio_mac);

    memset(&st->mac_cfg, 0, sizeof(st->mac_cfg));
    MSS_MAC_cfg_struct_def_init(&st->mac_cfg);
    st->mac_cfg.speed_duplex_select = MSS_MAC_ANEG_ALL_SPEEDS;
    memcpy(st->mac_cfg.mac_addr, hw->mac_addr, 6U);
    st->mac_cfg.tsu_clock_select = 1U;
    st->mac_cfg.phy_controller = hw->mdio_mac;
    st->mac_cfg.phy_addr = hw->phy_addr;
    st->mac_cfg.phy_type = hw->phy_type;
    st->mac_cfg.phy_flags = hw->phy_flags;
    st->mac_cfg.pcs_phy_addr = hw->pcs_phy_addr;
    st->mac_cfg.interface_type = hw->interface_type;
    st->mac_cfg.phy_autonegotiate = hw->phy_autonegotiate;
    st->mac_cfg.phy_mac_autonegotiate = hw->phy_mac_autonegotiate;
    st->mac_cfg.phy_get_link_status = hw->phy_get_link_status;
    st->mac_cfg.phy_init = hw->phy_init;
    st->mac_cfg.phy_set_link_speed = hw->phy_set_link_speed;

    (void)snprintf(msg, sizeof(msg),
                   "[HW %c%c] Calling MSS_MAC_init (phy=%u, pcs=%u, addr=%u, if=%u)...\r\n",
                   hw->if_name[0], hw->if_name[1],
                   (unsigned int)hw->phy_type,
                   (unsigned int)hw->pcs_phy_addr,
                   (unsigned int)hw->phy_addr,
                   (unsigned int)hw->interface_type);
    log_msg(msg);

    /* Initialize MAC hardware, PCS/SGMII interface, and external PHY */
    MSS_MAC_init(mac, &st->mac_cfg);

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] MSS_MAC_init returned.\r\n",
                   hw->if_name[0], hw->if_name[1]);
    log_msg(msg);

    /* Attach TX completion and RX frame callbacks before arming RX descriptors */
    MSS_MAC_set_tx_callback(mac, 0U, mac_hw_tx_isr_cb);
    MSS_MAC_set_rx_callback(mac, 0U, mac_hw_rx_isr_cb);

    /* Prime all RX DMA ring slots; arm RX interrupt on the final descriptor */
    for (uint32_t count = 0U; count < MSS_MAC_RX_RING_SIZE; ++count) {
        int enable = (count != (MSS_MAC_RX_RING_SIZE - 1U)) ? 0 : -1;
        (void)MSS_MAC_receive_pkt(mac, 0U, st->rx_buf[count], 0U, enable);
    }

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] DMA RX/TX descriptors armed.\r\n",
                   hw->if_name[0], hw->if_name[1]);
    log_msg(msg);
}

/**
 * @brief Initializes hardware state and MAC/PHY/DMA rings for all ports in `NET_PORT_LIST`.
 */
void low_level_init(void)
{
    for (uint32_t i = 0U; i < MAC_HW_PORT_COUNT; ++i) {
        memset(&s_hw_ports[i], 0, sizeof(s_hw_ports[i]));
        s_hw_ports[i].port_idx = i;
        s_hw_ports[i].desc = &s_hw_descs[i];
        mac_hw_init_port(&s_hw_ports[i]);
    }
}

/**
 * @brief Sets PLIC priority and enables external interrupts for every configured MAC port.
 *
 * @param priority PLIC interrupt priority assigned to each MAC IRQ.
 */
void mac_hw_enable_irqs(uint8_t priority)
{
    for (uint32_t i = 0U; i < MAC_HW_PORT_COUNT; ++i) {
        PLIC_IRQn_Type irqn = s_hw_descs[i].irqn;
        PLIC_SetPriority(irqn, priority);
        PLIC_EnableIRQ(irqn);
    }
}

/**
 * @brief Queries current PHY link state, speed, and duplex mode for `port_idx`.
 *
 * @param port_idx    Zero-based hardware port index.
 * @param link_up     Optional output set to `true` when link is up, `false` when down.
 * @param speed       Optional output receiving negotiated `mss_mac_speed_t`.
 * @param full_duplex Optional output receiving duplex flag (`1` = full duplex, `0` = half).
 * @return `true` if status was queried, `false` if `port_idx` or MAC device is invalid.
 */
bool mac_hw_get_link_status(uint32_t port_idx, bool *link_up,
                            mss_mac_speed_t *speed, uint8_t *full_duplex)
{
    if (port_idx >= MAC_HW_PORT_COUNT) {
        return false;
    }
    mss_mac_instance_t *mac = s_hw_descs[port_idx].mac_dev;
    if (mac == NULL) {
        return false;
    }

    mss_mac_speed_t spd = MSS_MAC_1000MBPS; /* Default speed reading */
    uint8_t fd = 1U;                       /* Default full-duplex reading */
    uint8_t up = MSS_MAC_get_link_status(mac, &spd, &fd);

    if (link_up != NULL) {
        *link_up = (up != 0U);
    }
    if (speed != NULL) {
        *speed = spd;
    }
    if (full_duplex != NULL) {
        *full_duplex = fd;
    }
    return true;
}

/**
 * @brief Copies a raw Ethernet frame into a rotating 16-byte aligned TX buffer and transmits it.
 *
 * Pads frames shorter than `MAC_HW_ETH_MIN_LEN` (60 bytes) with zeros before calling
 * `MSS_MAC_send_pkt()`.
 *
 * @param port_idx Zero-based hardware port index.
 * @param buf      Pointer to raw Ethernet frame data.
 * @param len      Frame length in bytes (excluding FCS).
 * @return `true` if queued to hardware successfully, `false` otherwise.
 */
bool mac_hw_send_frame(uint32_t port_idx, const uint8_t *buf, uint32_t len)
{
    if ((port_idx >= MAC_HW_PORT_COUNT) || (buf == NULL)) {
        return false;
    }

    mac_hw_port_state_t *st = &s_hw_ports[port_idx];
    mss_mac_instance_t *mac = st->desc->mac_dev;
    if ((mac == NULL) || (len > MAC_HW_PACKET_MAX)) {
        return false;
    }
    if (mac->queue[0].nb_available_tx_desc == 0U) {
        return false;
    }

    /* Advance rotating TX buffer slot so back-to-back frames do not overwrite in-flight DMA data */
    uint32_t slot = st->tx_ring_head;
    st->tx_ring_head = (st->tx_ring_head + 1U) % MAC_HW_TX_RING_SLOTS;
    uint8_t *tx_buf = st->tx_buf[slot];

    memcpy(tx_buf, buf, len);
    if (len < MAC_HW_ETH_MIN_LEN) {
        memset(&tx_buf[len], 0, MAC_HW_ETH_MIN_LEN - len);
        len = MAC_HW_ETH_MIN_LEN;
    }

    return (MSS_MAC_send_pkt(mac, 0U, tx_buf, len, (void *)1) == MSS_MAC_SUCCESS);
}