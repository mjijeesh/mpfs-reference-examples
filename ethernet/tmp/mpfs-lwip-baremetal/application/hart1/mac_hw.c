/* mac_hw.c */
#include <stdio.h>
#include <string.h>
#include "board_config.h"
#include "mac_hw.h"
#include "drivers/mss/mss_ethernet_mac/phy.h"

/* Minimum Ethernet frame length excluding FCS (bytes) */
#define MAC_HW_ETH_MIN_LEN    60U

/* TX DMA staging ring depth (smaller under LIM memory constraints) */
#if defined(MEM_TARGET_LIM)
#define MAC_HW_TX_RING_SLOTS  4U
#else
#define MAC_HW_TX_RING_SLOTS  8U
#endif

/* PolarFire SoC MSS Ethernet MAC (GEM0 and GEM1) register base addresses */
#define MAC_HW_GEM0_BASE_ADDR 0x20110000UL
#define MAC_HW_GEM1_BASE_ADDR 0x20112000UL

/**
 * @brief Static hardware descriptor for a single Ethernet MAC/PHY port.
 */
typedef struct {
    const char          if_name[2];       /* Short interface prefix (e.g., "e0", "e1") */
    const char         *label;            /* Board/PHY description for console logs */
    mss_mac_instance_t *mac_dev;          /* Driver instance (e.g., &g_mac0 or &g_mac1) */
    mss_mac_instance_t *mdio_mac;         /* MAC instance owning the MDIO bus for this PHY */
    PLIC_IRQn_Type      irqn;             /* PLIC interrupt line for this MAC */
    uint8_t             phy_addr;         /* External PHY MDIO address */
    uint8_t             pcs_phy_addr;     /* SGMII/TBI PCS address if used */
    uint8_t             phy_type;         /* PHY driver type identifier */
    uint32_t            phy_flags;        /* PHY-specific configuration flags */
    uint32_t            interface_type;   /* MAC-to-PHY interface mode (e.g., SGMII/TBI) */
    __typeof__(((mss_mac_cfg_t *)0)->phy_init)              phy_init;
    __typeof__(((mss_mac_cfg_t *)0)->phy_set_link_speed)    phy_set_link_speed;
    __typeof__(((mss_mac_cfg_t *)0)->phy_autonegotiate)     phy_autonegotiate;
    __typeof__(((mss_mac_cfg_t *)0)->phy_mac_autonegotiate) phy_mac_autonegotiate;
    __typeof__(((mss_mac_cfg_t *)0)->phy_get_link_status)   phy_get_link_status;
    uint8_t             mac_addr[6];      /* Default 48-bit MAC address */
    uint8_t             static_ip[4];     /* Static IPv4 fallback address */
    uint8_t             static_mask[4];   /* Static IPv4 fallback subnet mask */
    uint8_t             static_gw[4];     /* Static IPv4 fallback gateway */
} mac_hw_desc_t;

/* Single-port fallback descriptor when board_config.h defines legacy APP_* macros */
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
 * @brief Runtime DMA buffers and IRQ state for a single MAC port.
 */
typedef struct {
    uint32_t             port_idx;                                                            /* Index into s_hw_descs */
    const mac_hw_desc_t *desc;                                                                /* Pointer to static port config */
    mss_mac_cfg_t        mac_cfg;                                                             /* MSS MAC driver configuration struct */
    uint8_t              rx_buf[MSS_MAC_RX_RING_SIZE][MSS_MAC_MAX_RX_BUF_SIZE] __attribute__((aligned(16))); /* Aligned RX DMA buffers */
    uint8_t              tx_buf[MAC_HW_TX_RING_SLOTS][MAC_HW_TX_SLOT_SIZE] __attribute__((aligned(16)));       /* Aligned TX DMA buffers */
    volatile uint32_t    tx_ring_head;                                                       /* Next TX staging slot index */
    bool                 irq_enabled;                                                         /* Tracks intended PLIC IRQ enable state */
} mac_hw_port_state_t;

/* Compile-time table of Ethernet ports for the target board */
static const mac_hw_desc_t s_hw_descs[] = {
    NET_PORT_LIST
};

#define MAC_HW_PORT_COUNT ((uint32_t)(sizeof(s_hw_descs) / sizeof(s_hw_descs[0])))

/* Per-port hardware runtime state and upper-layer callback pointers */
static mac_hw_port_state_t s_hw_ports[MAC_HW_PORT_COUNT];
static mac_hw_rx_notify_fn s_rx_notify_cb = NULL;
static mac_hw_tx_notify_fn s_tx_notify_cb = NULL;
static void *s_notify_ctx = NULL;

/**
 * @brief Emits a diagnostic string to the board UART console.
 */
static void mac_hw_log(const char *s)
{
    MSS_UART_polled_tx_string(APP_UART, (const uint8_t *)s);
}

/**
 * @brief Finds the port state entry matching an `mss_mac_instance_t` pointer.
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
 * @brief RX DMA callback: passes valid frames to upper layer and re-arms the RX descriptor.
 */
void mac_rx_callback(void *this_mac, uint32_t queue_no, uint8_t *p_rx_packet,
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

    /* Re-submit the RX buffer back to the MAC DMA ring so reception continues */
    (void)MSS_MAC_receive_pkt((mss_mac_instance_t *)this_mac, 0U, p_rx_packet, 0U, 1);
}

/**
 * @brief TX DMA callback: notifies upper layer that a frame transmission completed.
 */
void mac_tx_callback(void *this_mac, uint32_t queue_no,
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

uint32_t mac_hw_port_count(void)
{
    return MAC_HW_PORT_COUNT;
}

const char *mac_hw_if_name(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].if_name : "e0";
}

const char *mac_hw_label(uint32_t port_idx)
{
    if ((port_idx >= MAC_HW_PORT_COUNT) || (s_hw_descs[port_idx].label == NULL)) {
        return "MAC";
    }
    return s_hw_descs[port_idx].label;
}

PLIC_IRQn_Type mac_hw_irqn(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].irqn : (PLIC_IRQn_Type)0;
}

mss_mac_instance_t *mac_hw_get_mac_dev(uint32_t port_idx)
{
    return (port_idx < MAC_HW_PORT_COUNT) ? s_hw_descs[port_idx].mac_dev : NULL;
}

void mac_hw_copy_mac_addr(uint32_t port_idx, uint8_t dst[6])
{
    if ((port_idx < MAC_HW_PORT_COUNT) && (dst != NULL)) {
        memcpy(dst, s_hw_descs[port_idx].mac_addr, 6U);
    }
}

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

void mac_hw_set_callbacks(mac_hw_rx_notify_fn rx_cb, mac_hw_tx_notify_fn tx_cb, void *user_ctx)
{
    s_rx_notify_cb = rx_cb;
    s_tx_notify_cb = tx_cb;
    s_notify_ctx = user_ctx;
}

/**
 * @brief Ensures the MDIO management port is enabled on the MAC controller driving PHY MDIO.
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
 * @brief Configures and initializes a single MAC/PHY instance and primes its RX DMA ring.
 */
static void mac_hw_init_port(mac_hw_port_state_t *st)
{
    char msg[192];
    const mac_hw_desc_t *hw = st->desc;
    mss_mac_instance_t *mac = hw->mac_dev;

    (void)snprintf(msg, sizeof(msg), "[HW %c%c] Initializing %s...\r\n",
                   hw->if_name[0], hw->if_name[1], hw->label);
    mac_hw_log(msg);

    mac_hw_prepare_mdio_controller(hw->mdio_mac);

    /* Populate MSS MAC driver configuration from static hardware descriptor */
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

    MSS_MAC_init(mac, &st->mac_cfg);

    MSS_MAC_set_tx_callback(mac, 0U, mac_tx_callback);
    MSS_MAC_set_rx_callback(mac, 0U, mac_rx_callback);

    /* Prime all RX DMA descriptors; enable RX on the final descriptor submission */
    for (uint32_t count = 0U; count < MSS_MAC_RX_RING_SIZE; ++count) {
        int enable = (count != (MSS_MAC_RX_RING_SIZE - 1U)) ? 0 : -1;
        (void)MSS_MAC_receive_pkt(mac, 0U, st->rx_buf[count], 0U, enable);
    }

    (void)snprintf(msg, sizeof(msg), "[MAC %c%c] %s ready (RX ring=%u, avail_rx=%u, avail_tx=%u)\r\n",
                   hw->if_name[0], hw->if_name[1],
                   hw->label,
                   (unsigned int)MSS_MAC_RX_RING_SIZE,
                   (unsigned int)mac->queue[0].nb_available_rx_desc,
                   (unsigned int)mac->queue[0].nb_available_tx_desc);
    mac_hw_log(msg);
}

void mac_hw_init(void)
{
    for (uint32_t i = 0U; i < MAC_HW_PORT_COUNT; ++i) {
        memset(&s_hw_ports[i], 0, sizeof(s_hw_ports[i]));
        s_hw_ports[i].port_idx = i;
        s_hw_ports[i].desc = &s_hw_descs[i];
        mac_hw_init_port(&s_hw_ports[i]);
    }
}

void mac_hw_enable_irqs(uint8_t priority)
{
    for (uint32_t i = 0U; i < MAC_HW_PORT_COUNT; ++i) {
        PLIC_IRQn_Type irqn = s_hw_descs[i].irqn;
        PLIC_SetPriority(irqn, priority);
        PLIC_EnableIRQ(irqn);
        s_hw_ports[i].irq_enabled = true;
    }
}

void mac_hw_set_irq_enabled(uint32_t port_idx, bool enabled)
{
    if (port_idx >= MAC_HW_PORT_COUNT) {
        return;
    }
    PLIC_IRQn_Type irqn = s_hw_descs[port_idx].irqn;
    if (enabled) {
        PLIC_EnableIRQ(irqn);
        s_hw_ports[port_idx].irq_enabled = true;
    } else {
        PLIC_DisableIRQ(irqn);
        s_hw_ports[port_idx].irq_enabled = false;
    }
}

uint32_t mac_hw_irq_disable(uint32_t port_idx)
{
    if (port_idx >= MAC_HW_PORT_COUNT) {
        return 0U;
    }
    uint32_t was_enabled = s_hw_ports[port_idx].irq_enabled ? 1U : 0U;
    if (was_enabled != 0U) {
        PLIC_DisableIRQ(s_hw_descs[port_idx].irqn);
    }
    return was_enabled;
}

void mac_hw_irq_restore(uint32_t port_idx, uint32_t prev_state)
{
    if ((port_idx < MAC_HW_PORT_COUNT) && (prev_state != 0U) && s_hw_ports[port_idx].irq_enabled) {
        PLIC_EnableIRQ(s_hw_descs[port_idx].irqn);
    }
}

bool mac_hw_link_status(uint32_t port_idx, bool *link_up,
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

const char *mac_hw_speed_str(mss_mac_speed_t speed)
{
    switch (speed) {
        case MSS_MAC_10MBPS:   return "10 Mbps";
        case MSS_MAC_100MBPS:  return "100 Mbps";
        case MSS_MAC_1000MBPS: return "1000 Mbps";
        default:               return "Unknown";
    }
}

bool mac_hw_tx_ready(uint32_t port_idx)
{
    if (port_idx >= MAC_HW_PORT_COUNT) {
        return false;
    }
    mss_mac_instance_t *mac = s_hw_descs[port_idx].mac_dev;
    return (mac != NULL) && (mac->queue[0].nb_available_tx_desc > 0U);
}

bool mac_hw_send(uint32_t port_idx, const uint8_t *buf, uint32_t len)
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

    /* Copy packet into next aligned TX buffer slot and zero-pad runt frames to 60 bytes */
    uint32_t slot = st->tx_ring_head;
    st->tx_ring_head = (st->tx_ring_head + 1U) % MAC_HW_TX_RING_SLOTS;
    uint8_t *tx_buf = st->tx_buf[slot];

    memcpy(tx_buf, buf, len);
    if (len < MAC_HW_ETH_MIN_LEN) {
        memset(&tx_buf[len], 0, MAC_HW_ETH_MIN_LEN - len);
        len = MAC_HW_ETH_MIN_LEN;
    }

    /* Guard TX ring submission against concurrent MAC IRQ handler access */
    uint32_t irq_state = mac_hw_irq_disable(port_idx);
    uint8_t status = MSS_MAC_send_pkt(mac, 0U, tx_buf, len, (void *)1);
    mac_hw_irq_restore(port_idx, irq_state);

    return (status == MSS_MAC_SUCCESS);
}