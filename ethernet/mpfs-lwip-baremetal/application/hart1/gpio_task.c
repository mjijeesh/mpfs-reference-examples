/* gpio_task.c */
#include <stdio.h>
#include <string.h>
#include "gpio_task.h"
#include "board_config.h"

/* Disabled by default so CLI typing isn't interrupted by background packet logs */
volatile bool g_debug_monitor = false;

/* Null-terminated rolling character buffer holding recent log output for web clients */
char g_web_log_buf[2048] = "";

/* Tracks current logical LED state shared between CLI and HTTP dashboard */
volatile bool g_led_state = false;


void set_led_state(bool on)
{
    char msg[96]; /* Formatted LED state change log message */
    g_led_state = on;
    board_led_set(on ? 1U : 0U);
    (void)snprintf(msg, sizeof(msg), "[CMD] LED -> %s\r\n", on ? "ON" : "OFF");
    log_msg(msg);
}

void toggle_led_state(void)
{
    set_led_state(!g_led_state);
}