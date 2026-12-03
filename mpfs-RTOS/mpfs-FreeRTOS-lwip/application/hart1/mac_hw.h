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

/* Maximum standard Ethernet frame size (without preamble/SFD/FCS) accepted by the driver */
#define MAC_HW_PACKET_MAX   1518U

/* Size of each 16-byte aligned TX DMA staging slot in bytes (with headroom above 1518 B) */
#define MAC_HW_TX_SLOT_SIZE 1536U

/**
 * @brief Callback signature invoked from RX ISR when a complete frame arrives on `port_idx`.
 *
 * @param port_idx  Zero-based hardware port index that received the frame.
 * @param frame     Pointer to the received Ethernet frame bytes.
 * @param len       Length of the received frame in bytes.
 * @param user_ctx  Opaque context pointer originally passed to `mac_hw_set_callbacks()`.
 */
typedef void (*mac_hw_rx_notify_fn)(uint32_t port_idx, const uint8_t *frame, uint32_t len, void *user_ctx);

/**
 * @brief Callback signature invoked from TX completion ISR for `port_idx`.
 *
 * @param port_idx  Zero-based hardware port index that completed transmission.
 * @param user_ctx  Opaque context pointer originally passed to `mac_hw_set_callbacks()`.
 */
typedef void (*mac_hw_tx_notify_fn)(uint32_t port_idx, void *user_ctx);

/* Hardware bring-up, interrupt, and callback registration APIs */
void low_level_init(void);
void mac_hw_enable_irqs(uint8_t priority);
void mac_hw_set_callbacks(mac_hw_rx_notify_fn rx_cb, mac_hw_tx_notify_fn tx_cb, void *user_ctx);

/* Port metadata and MAC/PHY query APIs */
uint32_t mac_hw_port_count(void);
const char *mac_hw_if_name(uint32_t port_idx);
const char *mac_hw_label(uint32_t port_idx);
PLIC_IRQn_Type mac_hw_irqn(uint32_t port_idx);
mss_mac_instance_t *mac_hw_get_mac_dev(uint32_t port_idx);
void mac_hw_copy_mac_addr(uint32_t port_idx, uint8_t dst[6]);
void mac_hw_copy_static_ipv4(uint32_t port_idx, uint8_t ip[4], uint8_t mask[4], uint8_t gw[4]);
bool mac_hw_get_link_status(uint32_t port_idx, bool *link_up, mss_mac_speed_t *speed, uint8_t *full_duplex);

/* Frame transmission API */
bool mac_hw_send_frame(uint32_t port_idx, const uint8_t *buf, uint32_t len);

#endif /* MAC_HW_H */