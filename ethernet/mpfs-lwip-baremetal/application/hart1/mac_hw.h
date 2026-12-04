/* mac_hw.h */
#ifndef MAC_HW_H
#define MAC_HW_H

#include <stdint.h>
#include <stdbool.h>
#include "mpfs_hal/mss_hal.h"
#include "drivers/mss/mss_ethernet_mac/mss_ethernet_registers.h"
#include "drivers/mss/mss_ethernet_mac/mss_ethernet_mac_sw_cfg.h"
#include "drivers/mss/mss_ethernet_mac/mss_ethernet_mac_regs.h"
#include "drivers/mss/mss_ethernet_mac/mss_ethernet_mac.h"

/* Maximum Ethernet frame payload/frame size accepted by hardware layer (bytes) */
#define MAC_HW_PACKET_MAX   1518U

/* Aligned TX staging/DMA slot size per Ethernet frame */
#define MAC_HW_TX_SLOT_SIZE 1536U

/**
 * @brief Callback invoked when a valid Ethernet frame arrives on a MAC port.
 *
 * @param port_idx Zero-based index of the receiving Ethernet port.
 * @param frame    Pointer to raw received Ethernet frame bytes.
 * @param len      Length of the received frame in bytes.
 * @param user_ctx Opaque caller context pointer registered via `mac_hw_set_callbacks`.
 */
typedef void (*mac_hw_rx_notify_fn)(uint32_t port_idx, const uint8_t *frame, uint32_t len, void *user_ctx);

/**
 * @brief Callback invoked when a MAC transmit completion event occurs.
 *
 * @param port_idx Zero-based index of the transmitting Ethernet port.
 * @param user_ctx Opaque caller context pointer registered via `mac_hw_set_callbacks`.
 */
typedef void (*mac_hw_tx_notify_fn)(uint32_t port_idx, void *user_ctx);

/**
 * @brief Initializes MDIO controllers, MAC instances, PHY/SGMII configs, and RX DMA rings.
 *
 * Does not enable PLIC IRQs; call `mac_hw_enable_irqs()` after stack/server setup.
 */
void mac_hw_init(void);

/**
 * @brief Sets PLIC priority and enables external IRQs for all configured MAC ports.
 *
 * @param priority PLIC interrupt priority level assigned to each MAC IRQ line.
 */
void mac_hw_enable_irqs(uint8_t priority);

/**
 * @brief Enables or disables the PLIC interrupt line for a specific MAC port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @param enabled  `true` to enable the IRQ, `false` to disable it.
 */
void mac_hw_set_irq_enabled(uint32_t port_idx, bool enabled);

/**
 * @brief Temporarily disables a port's PLIC IRQ and returns its prior enabled state.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return `1U` if the IRQ was previously enabled, or `0U` otherwise.
 */
uint32_t mac_hw_irq_disable(uint32_t port_idx);

/**
 * @brief Restores a port's PLIC IRQ state after a temporary `mac_hw_irq_disable()` call.
 *
 * @param port_idx   Zero-based Ethernet port index.
 * @param prev_state Previous state returned by `mac_hw_irq_disable()`.
 */
void mac_hw_irq_restore(uint32_t port_idx, uint32_t prev_state);

/**
 * @brief Registers upper-layer RX and TX notification callbacks for MAC events.
 *
 * @param rx_cb    Callback for received Ethernet frames (may be `NULL`).
 * @param tx_cb    Callback for TX completion notifications (may be `NULL`).
 * @param user_ctx Opaque user context passed to callbacks.
 */
void mac_hw_set_callbacks(mac_hw_rx_notify_fn rx_cb, mac_hw_tx_notify_fn tx_cb, void *user_ctx);

/**
 * @brief Returns the number of configured Ethernet hardware ports.
 *
 * @return Configured port count.
 */
uint32_t mac_hw_port_count(void);

/**
 * @brief Returns the two-character interface prefix (e.g., `"e0"` or `"e1"`) for a port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return Pointer to two-character interface name string.
 */
const char *mac_hw_if_name(uint32_t port_idx);

/**
 * @brief Returns the human-readable PHY/MAC board label for a port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return Pointer to port description string.
 */
const char *mac_hw_label(uint32_t port_idx);

/**
 * @brief Returns the PLIC interrupt number (`PLIC_IRQn_Type`) for a port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return PLIC IRQ identifier.
 */
PLIC_IRQn_Type mac_hw_irqn(uint32_t port_idx);

/**
 * @brief Returns the underlying PolarFire MSS MAC driver instance pointer for a port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return Pointer to `mss_mac_instance_t`, or `NULL` if `port_idx` is invalid.
 */
mss_mac_instance_t *mac_hw_get_mac_dev(uint32_t port_idx);

/**
 * @brief Copies the 6-byte hardware MAC address of a port into `dst`.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @param dst      Destination buffer of at least 6 bytes.
 */
void mac_hw_copy_mac_addr(uint32_t port_idx, uint8_t dst[6]);

/**
 * @brief Copies fallback static IPv4 address, netmask, and gateway for a port.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @param ip       Output buffer for 4-byte IPv4 address (may be `NULL`).
 * @param mask     Output buffer for 4-byte subnet mask (may be `NULL`).
 * @param gw       Output buffer for 4-byte default gateway (may be `NULL`).
 */
void mac_hw_copy_static_ipv4(uint32_t port_idx, uint8_t ip[4], uint8_t mask[4], uint8_t gw[4]);

/**
 * @brief Queries current PHY/MAC link state, speed, and duplex mode for a port.
 *
 * @param port_idx    Zero-based Ethernet port index.
 * @param link_up     Output flag set to `true` when link is up (may be `NULL`).
 * @param speed       Output negotiated link speed (may be `NULL`).
 * @param full_duplex Output non-zero for full-duplex, zero for half-duplex (may be `NULL`).
 * @return `true` if status was queried successfully, `false` otherwise.
 */
bool mac_hw_link_status(uint32_t port_idx, bool *link_up, mss_mac_speed_t *speed, uint8_t *full_duplex);

/**
 * @brief Converts an `mss_mac_speed_t` enum value into a printable speed string.
 *
 * @param speed Negotiated MAC speed enum.
 * @return Human-readable speed string (e.g., `"1000 Mbps"`).
 */
const char *mac_hw_speed_str(mss_mac_speed_t speed);

/**
 * @brief Checks whether at least one TX DMA descriptor is available on queue 0.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @return `true` if a TX descriptor is available, `false` otherwise.
 */
bool mac_hw_tx_ready(uint32_t port_idx);

/**
 * @brief Copies a frame into a 16-byte aligned TX slot, pads to 60 bytes if needed, and queues TX.
 *
 * @param port_idx Zero-based Ethernet port index.
 * @param buf      Pointer to raw Ethernet frame buffer.
 * @param len      Frame byte length (`<= MAC_HW_PACKET_MAX`).
 * @return `true` if `MSS_MAC_send_pkt()` accepted the frame, `false` otherwise.
 */
bool mac_hw_send(uint32_t port_idx, const uint8_t *buf, uint32_t len);

/**
 * @brief PolarFire MSS MAC RX completion callback; forwards frame and re-arms RX descriptor.
 */
void mac_rx_callback(void *this_mac, uint32_t queue_no, uint8_t *p_rx_packet,
                     uint32_t pckt_length, mss_mac_rx_desc_t *cdesc,
                     void *caller_info);

/**
 * @brief PolarFire MSS MAC TX completion callback; notifies upper layer of completed TX.
 */
void mac_tx_callback(void *this_mac, uint32_t queue_no,
                     mss_mac_tx_desc_t *cdesc, void *caller_info);

#endif /* MAC_HW_H */