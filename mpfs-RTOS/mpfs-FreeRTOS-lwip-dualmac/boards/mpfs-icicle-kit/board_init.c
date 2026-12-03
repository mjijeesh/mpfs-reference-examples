/**
 * @file board_init.c
 * @brief Board-level clock, reset, UART, LED GPIO, and PLIC initialization.
 */

#include "board_config.h"

/* Cached logical LED state (1 = on, 0 = off) independent of active polarity */
static uint8_t s_led_logical_state = 0U;


/* PolarFire SoC SYSREG bit masks for GEM0 (bit 1) and GEM1 (bit 2) */
#define BOARD_GEM0_MASK ((uint32_t)(1U << 1))
#define BOARD_GEM1_MASK ((uint32_t)(1U << 2))
#define BOARD_GEMS_MASK (BOARD_GEM0_MASK | BOARD_GEM1_MASK)



/* --------------------------------------------------------------------------
 * Board LED Helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Convert a logical LED state (on/off) into a physical GPIO pin level.
 */
static uint32_t board_led_logical_to_pin_level(uint8_t logical_on)
{
#if defined(BOARD_LED_ACTIVE_HIGH) && (BOARD_LED_ACTIVE_HIGH == 0U)
    return (logical_on != 0U) ? 0U : 1U;
#else
    return (logical_on != 0U) ? 1U : 0U;
#endif
}

/**
 * @brief Set the board LED to a logical on (non-zero) or off (0) state.
 */
void board_led_set(uint8_t logical_on)
{
    s_led_logical_state = (logical_on != 0U) ? 1U : 0U;
    MSS_GPIO_set_output(BOARD_LED_GPIO,
                        BOARD_LED_PIN,
                        board_led_logical_to_pin_level(s_led_logical_state));
}

/**
 * @brief Toggle the board LED between logical on and off states.
 */
void board_led_toggle(void)
{
    board_led_set((s_led_logical_state != 0U) ? 0U : 1U);
}

/**
 * @brief Enable LED GPIO clock/reset, configure pin as output, and turn it off.
 */
void board_led_init(void)
{
    (void)mss_config_clk_rst(BOARD_LED_PERIPH,
                             (uint8_t)MPFS_HAL_FIRST_HART,
                             PERIPHERAL_ON);

    MSS_GPIO_init(BOARD_LED_GPIO);
    MSS_GPIO_config(BOARD_LED_GPIO, BOARD_LED_PIN, MSS_GPIO_OUTPUT_MODE);
    board_led_set(0U);
}

/* --------------------------------------------------------------------------
 * Board UART Initialization
 * -------------------------------------------------------------------------- */

/**
 * @brief Enable UART clock/reset and initialize the console serial port.
 */
void board_uart_init(void)
{
    (void)mss_config_clk_rst(BOARD_UART_PERIPH,
                             (uint8_t)MPFS_HAL_FIRST_HART,
                             PERIPHERAL_ON);

    MSS_UART_init(APP_UART,
                  BOARD_UART_BAUD,
                  BOARD_UART_LINE_CFG);
}

/* --------------------------------------------------------------------------
 * Top-Level Peripheral Bring-Up
 * -------------------------------------------------------------------------- */

/**
 * @brief Release soft resets, enable clocks, initialize UART/LED/MAC0, and init PLIC.
 */
void board_periph_init(void)
{
    SYSREG->SOFT_RESET_CR   = 0U;
    SYSREG->SUBBLK_CLOCK_CR = 0xFFFFFFFFUL;

    board_uart_init();
    board_led_init();

    /* Enable MAC0 clock/reset for upcoming network bring-up */
    (void)mss_config_clk_rst(MSS_PERIPH_MAC0,
                             (uint8_t)MPFS_HAL_FIRST_HART,
                             PERIPHERAL_ON);
    
    /* Enable MAC1 clock/reset for upcoming network bring-up */
    (void)mss_config_clk_rst(MSS_PERIPH_MAC1,
                             (uint8_t)MPFS_HAL_FIRST_HART,
                             PERIPHERAL_ON);
    
                             /* Pulse GEM0/GEM1 soft reset bits matching the working HSS netboot sequence */
    SYSREG->SUBBLK_CLOCK_CR |= BOARD_GEMS_MASK;
    SYSREG->SOFT_RESET_CR   |= BOARD_GEMS_MASK;
    for (volatile int d = 0; d < 10000; d++) {
    }
    SYSREG->SOFT_RESET_CR   &= ~BOARD_GEMS_MASK;
    

    /* Initialize PLIC controller (global interrupts remain controlled by FreeRTOS) */
    PLIC_init();
}