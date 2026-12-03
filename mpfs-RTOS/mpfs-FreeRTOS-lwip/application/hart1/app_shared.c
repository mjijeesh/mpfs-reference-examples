/* app_shared.c */
#include <stdio.h>
#include <string.h>
#include "app_shared.h"
#include "board_config.h"

/* Disabled by default so CLI typing isn't interrupted by background packet logs */
volatile bool g_debug_monitor = false;

/* Null-terminated rolling character buffer holding recent log output for web clients */
char g_web_log_buf[2048] = "";

/* Tracks current logical LED state shared between CLI and HTTP dashboard */
volatile bool g_led_state = false;

/**
 * @brief Appends `msg` to UART and `g_web_log_buf`, trimming the oldest half when full.
 *
 * @param msg Null-terminated log message string.
 */
void log_msg(const char *msg)
{
    if (msg == NULL) {
        return;
    }

    /* 1. Emit immediately to serial console */
    PRINT_STRING(msg);

    /* 2. Append to rolling web terminal buffer */
    size_t cur_len = strlen(g_web_log_buf); /* Current characters stored in `g_web_log_buf` */
    size_t msg_len = strlen(msg);           /* Length of incoming message */

    if (msg_len >= sizeof(g_web_log_buf) - 1U) {
        size_t start = msg_len - (sizeof(g_web_log_buf) - 1U); /* Keep tail that fits in buffer */
        memcpy(g_web_log_buf, msg + start, sizeof(g_web_log_buf) - 1U);
        g_web_log_buf[sizeof(g_web_log_buf) - 1U] = '\0';
        return;
    }

    if (cur_len + msg_len >= sizeof(g_web_log_buf) - 1U) {
        size_t trim_pos = cur_len / 2U; /* Discard oldest half to make room for new logs */
        memmove(g_web_log_buf, g_web_log_buf + trim_pos, cur_len - trim_pos);
        cur_len -= trim_pos;
        g_web_log_buf[cur_len] = '\0';
    }

    memcpy(g_web_log_buf + cur_len, msg, msg_len + 1U);
}

/**
 * @brief Updates hardware LED output and `g_led_state`, then logs the state change.
 *
 * @param on `true` to turn LED ON, `false` to turn LED OFF.
 */
void set_led_state(bool on)
{
    char msg[96]; /* Formatted LED state change log message */
    g_led_state = on;
    board_led_set(on ? 1U : 0U);
    (void)snprintf(msg, sizeof(msg), "[CMD] LED -> %s\r\n", on ? "ON" : "OFF");
    log_msg(msg);
}

/**
 * @brief Flips `g_led_state` to its opposite state.
 */
void toggle_led_state(void)
{
    set_led_state(!g_led_state);
}