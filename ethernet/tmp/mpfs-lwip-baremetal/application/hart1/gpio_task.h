/* gpio_task.h */
#ifndef GPIO_TASK_H
#define GPIO_TASK_H

#include <stdint.h>
#include <stdbool.h>

#include "mpfs_hal/mss_hal.h"
#include "drivers/mss/mss_mmuart/mss_uart.h"
#include "board_config.h"

/* Global flag toggling concise protocol packet summaries */
extern volatile bool g_debug_monitor;



/* Cached logical LED state (true = ON, false = OFF) */
extern volatile bool g_led_state;

/**
 * @brief Writes `msg` to UART and appends it to the rolling web log buffer `g_web_log_buf`.
 *
 * @param msg Null-terminated log message string.
 */
void log_msg(const char *msg);

/**
 * @brief Sets the board LED to `on` (`true` = ON, `false` = OFF) and logs the change.
 *
 * @param on Desired logical LED state.
 */
void set_led_state(bool on);

/**
 * @brief Toggles the board LED between ON and OFF and logs the resulting state.
 */
void toggle_led_state(void);

#endif /* GPIO_TASK_H */