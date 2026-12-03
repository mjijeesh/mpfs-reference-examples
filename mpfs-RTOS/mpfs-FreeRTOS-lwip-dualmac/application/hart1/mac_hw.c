/* mac_hw.c */
#include <stdio.h>
#include <string.h>
#include "mac_hw.h"
#include "app_shared.h"
#include "drivers/mss/mss_ethernet_mac/phy.h"

/* Minimum Ethernet frame length on the wire excluding FCS (14-byte header + 46-byte payload) */
#define MAC_HW_ETH_MIN_LEN    60U

/* Number of rotating TX DMA buffer slots maintained per port */
#define MAC_HW_TX_RING_SLOTS  8U

/* PolarFire SoC GEM0 and GEM1 register base addresses */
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
    __typeof__(((mss_mac_cfg_t *)0)->phy_init)              phy_init;              /* PHY init hook */
    __typeof__(((mss_mac_cfg_t *)0)->phy_set_link_speed)    phy_set_link_speed;    /* Link speed setter hook */
    __typeof__(((mss_mac_cfg_t *)0)->phy_autonegotiate)     phy_autonegotiate;     /* PHY autoneg hook */
    __typeof__(((mss_mac_cfg_t *)0)->phy_mac_autonegotiate) phy_mac_autonegotiate; /* MAC/PCS autoneg hook */
    __typeof__(((mss_mac_cfg_t *)0)->phy_get_link_status)   phy_get_link_status;   /* PHY link query hook */
    uint8_t             mac_addr[6];        /* Factory/configured 48-bit Ethernet MAC address */
    uint8_t             static_ip[4];       /* Default/fallback static IPv4 address */
    uint8_t             static_mask[4];     /* Default/fallback static IPv4 subnet mask */
    uint8_t             static_gw[4];       /* Default/fallback static IPv4 gateway */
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
    uint32_t             port_idx;          /* Zero-based port index */
    const mac_hw_desc_t *desc;              /* Pointer to constant hardware descriptor */
    mss_mac_cfg_t        mac_cfg;           /* MSS MAC configuration structure passed to MSS_MAC_init */
    uint8_t              rx_buf[MSS_MAC_RX_RING_SIZE][MSS_MAC_MAX_RX_BUF_SIZE] __attribute__((aligned(16))); /* RX DMA ring buffers */
    uint8_t              tx_buf[MAC_HW_TX_RING_SLOTS][MAC_HW_TX_SLOT_SIZE] __attribute__((aligned(16)));      /* TX DMA staging buffers */
    volatile uint32_t    tx_ring_head;      /* Next TX staging slot index to populate */
} mac_hw_port_state_t;

/* Constant table of all hardware Ethernet ports compiled for the target board */
static const mac_hw_desc_t s_hw_descs[] = {
    NET_PORT_LIST
};

/* Compile-time count of entries in `s_hw_descs` */
#define MAC_HW_PORT_COUNT ((uint32_t)(sizeof(s_hw_descs) / sizeof(s_hw_descs[0])))

/* Runtime hardware state array indexed by port number */
static mac_hw_port_state_t s_hw_ports[MAC_HW_PORT_COUNT];

/* Registered upper-layer callbacks for RX frames and TX completions */
static mac_hw_rx_notify_fn s_rx_notify_cb = NULL;
static mac_hw_tx_notify_fn s_tx_notify_cb = NULL;
static void *s_notify_ctx = NULL;

/**
 * @brief Resolves an MSS MAC instance pointer back to its `mac_hw_port_state_t` entry.
 *
 * Linearly scans `s_hw_ports` (typically 1–4 ports) so ISR callbacks can identify which port fired.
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
 * Maps `this_mac` to its port index, forwards valid frames to the registered upper-layer
 * RX callback, and re-arms the same DMA receive buffer in the MAC RX ring.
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

    (void)MSS_MAC_receive_pkt((mss_mac_instance_t *)this_mac, 0U, p_rx_packet, 0U, 1);
}

/**
 * @brief Low-level MSS MAC TX completion interrupt callback.
 *
 * Maps `this_mac` to its port index and notifies the upper layer that a frame completed TX.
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
 * @brief Returns the number of hardware Ethernet ports defined for this board.
 */
uint32_t mac_hw_port_count(void)
{
    return MAC_HW_PORT_COUNT;
}

/**
 * @brief Returns the two-character interface name pointer (e.g., `"e0"`) for `port_idx`.
 */
const char *mac_hw_if_name(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].if_name : "e0";
}

/**
 * @brief Returns the human-readable PHY/port label for `port_idx`, or `"MAC"` if unset.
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
 */
PLIC_IRQn_Type mac_hw_irqn(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].irqn : (PLIC_IRQn_Type)0;
}

/**
 * @brief Returns the `mss_mac_instance_t` device pointer for `port_idx`, or NULL if invalid.
 */
mss_mac_instance_t *mac_hw_get_mac_dev(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].mac_dev : NULL;
}

/**
 * @brief Copies the 6-byte hardware MAC address of `port_idx` into `dst`.
 */
void mac_hw_copy_mac_addr(uint32_t port_idx, uint8_t dst[6])
{
    if ((port_idx < MAC_HW_PORT_COUNT) && (dst != NULL)) {
        memcpy(dst, s_hw_descs[port_idx].mac_addr, 6U);
    }
}

/**
 * @brief Copies the configured static IPv4 address, netmask, and gateway for `port_idx`.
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
 * @brief Registers RX frame and TX completion callbacks used by the ISR handlers.
 */
void mac_hw_set_callbacks(mac_hw_rx_notify_fn rx_cb, mac_hw_tx_notify_fn tx_cb, void *user_ctx)
{
    s_rx_notify_cb = rx_cb;
    s_tx_notify_cb = tx_cb;
    s_notify_ctx = user_ctx;
}

/**
 * @brief Ensures the MDIO management port (`GEM_MAN_PORT_EN`) is enabled when MDIO is routed
 *        through a separate MAC controller (such as `g_mac1` for Icicle Kit J1 / `GEM0`).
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
 * @brief Initializes one MSS MAC instance, its PHY/MDIO hooks, ISR callbacks, and RX DMA ring.
 *
 * Populates `mss_mac_cfg_t` from `st->desc`, calls `MSS_MAC_init()`, attaches RX/TX callbacks,
 * and pre-posts all `MSS_MAC_RX_RING_SIZE` buffers to the hardware RX descriptor ring.
 */
static void mac_hw_init_port(mac_hw_port_state_t *st)
{
    char msg[192];
    const mac_hw_desc_t *hw = st->desc;
    mss_mac_instance_t *mac = hw->mac_dev;

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] Initializing %s...\r\n",
                   hw->if_name[0], hw->if_name[1], hw->label);
    log_msg(msg);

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

    MSS_MAC_init(mac, &st->mac_cfg);

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] MSS_MAC_init returned.\r\n",
                   hw->if_name[0], hw->if_name[1]);
    log_msg(msg);

    MSS_MAC_set_tx_callback(mac, 0U, mac_hw_tx_isr_cb);
    MSS_MAC_set_rx_callback(mac, 0U, mac_hw_rx_isr_cb);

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
 * Any non-NULL output pointer receives the corresponding link attribute; returns `false`
 * if `port_idx` is invalid or has no MAC instance.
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

    mss_mac_speed_t spd = MSS_MAC_1000MBPS;
    uint8_t fd = 1U;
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
 * @brief Copies a raw Ethernet frame into a rotating TX DMA buffer, pads short frames
 *        to 60 bytes, and submits it to `MSS_MAC_send_pkt()`.
 *
 * @return `true` if queued to hardware successfully, `false` on invalid args, oversized
 *         frame, unavailable TX descriptor, or driver error.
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