/* web_dashboard.c */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include "app_shared.h"
#include "board_config.h"
#include "net_tasks.h"
#include "lwip/apps/fs.h"
#include "lwip/ip4_addr.h"

/* Static 4 KB buffer holding the dynamically rendered HTML dashboard page */
static char g_html_buf[4096];

/**
 * @brief Inspects requested URI paths for LED control actions and applies them.
 *
 * @param name Requested URI path from lwIP `httpd` (`fs_open`).
 */
static void handle_web_command(const char *name)
{
    if (name == NULL) {
        return;
    }

    if (strstr(name, "led_toggle") != NULL) {
        log_msg("\r\n[WEB CMD] toggle led\r\n");
        toggle_led_state();
    } else if (strstr(name, "led_on") != NULL) {
        log_msg("\r\n[WEB CMD] led on\r\n");
        set_led_state(true);
    } else if (strstr(name, "led_off") != NULL) {
        log_msg("\r\n[WEB CMD] led off\r\n");
        set_led_state(false);
    }
}

/**
 * @brief Custom lwIP httpd filesystem open callback that generates the live HTML status page.
 *
 * @param file Output `fs_file` descriptor populated with buffer pointer and length.
 * @param name Requested URI path.
 * @return `ERR_OK` once the HTML response buffer is prepared.
 */
err_t fs_open(struct fs_file *file, const char *name)
{
    memset(file, 0, sizeof(struct fs_file));
    handle_web_command(name);

    struct netif *nif = net_port_get_netif(0U); /* Primary interface shown on dashboard */

    bool link_up = false;             /* Current PHY link state */
    mss_mac_speed_t speed = MSS_MAC_1000MBPS; /* Current negotiated link speed */
    uint8_t duplex = 1U;              /* Current negotiated duplex setting */
    (void)mac_hw_get_link_status(0U, &link_up, &speed, &duplex);

    const char *speed_str = "N/A"; /* Human-readable link speed label */
    if (link_up) {
        if (speed == MSS_MAC_10MBPS)        speed_str = "10 Mbps";
        else if (speed == MSS_MAC_100MBPS)  speed_str = "100 Mbps";
        else if (speed == MSS_MAC_1000MBPS) speed_str = "1000 Mbps";
    }

    char if_a = 'e', if_b = '0'; /* Interface two-character name */
    uint8_t mac[6] = {0};        /* Interface 48-bit MAC address */
    char ip_str[16] = "0.0.0.0"; /* Dotted-quad IPv4 address string */

    if (nif != NULL) {
        if_a = nif->name[0];
        if_b = nif->name[1];
        memcpy(mac, nif->hwaddr, 6U);
        ipaddr_ntoa_r(&nif->ip_addr, ip_str, sizeof(ip_str));
    }

    int len = snprintf(g_html_buf, sizeof(g_html_buf),
        "<!DOCTYPE html><html><head>"
        "<title>%s - MAC &amp; LED</title>"
        "<style>"
        "body{font-family:Arial,sans-serif;background:#111827;color:#f9fafb;padding:20px;}"
        ".box{background:#1f2937;padding:16px;border-radius:8px;max-width:520px;margin-bottom:16px;}"
        "table{width:100%%;border-collapse:collapse;}"
        "td{padding:6px 4px;border-bottom:1px solid #374151;}"
        ".btn{display:inline-block;padding:8px 14px;margin-right:8px;background:#2563eb;color:#fff;text-decoration:none;border-radius:4px;font-weight:bold;}"
        ".btn-sec{background:#4b5563;}"
        "pre{background:#030712;color:#34d399;padding:10px;border-radius:6px;max-height:140px;overflow:auto;}"
        "</style></head><body>"

        "<div class='box'><h2>MAC Interface Status</h2><table>"
        "<tr><td>Interface</td><td><b>%c%c</b></td></tr>"
        "<tr><td>MAC ID</td><td><b>%02X:%02X:%02X:%02X:%02X:%02X</b></td></tr>"
        "<tr><td>IP Address</td><td><b>%s</b></td></tr>"
        "<tr><td>Link / Speed</td><td><b>%s / %s</b></td></tr>"
        "</table></div>"

        "<div class='box'><h2>LED Control (GPIO2 Pin 17)</h2>"
        "<p>Current LED State: <b>%s</b></p>"
        "<a class='btn' href='/led_toggle'>Toggle LED</a>"
        "<a class='btn btn-sec' href='/led_on'>LED ON</a>"
        "<a class='btn btn-sec' href='/led_off'>LED OFF</a>"
        "</div>"

        "<div class='box'><h2>UART / Command Log</h2>"
        "<pre>%s</pre>"
        "<a class='btn btn-sec' href='/'>Refresh</a>"
        "</div>"

        "</body></html>",
        APP_BOARD_NAME,
        if_a, if_b,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        ip_str,
        link_up ? "UP" : "DOWN",
        speed_str,
        g_led_state ? "ON" : "OFF",
        (g_web_log_buf[0] != '\0') ? g_web_log_buf : "No commands yet."
    );

    if (len < 0) {
        len = 0;
    } else if ((size_t)len >= sizeof(g_html_buf)) {
        len = (int)(sizeof(g_html_buf) - 1U);
        g_html_buf[len] = '\0';
    }

    file->data = g_html_buf;
    file->len = len;
    file->index = file->len;
    return ERR_OK;
}

/**
 * @brief No-op custom httpd file close callback (static buffer requires no teardown).
 *
 * @param file Closed `fs_file` pointer (unused).
 */
void fs_close(struct fs_file *file) { (void)file; }

/**
 * @brief No-op custom httpd file read callback (full response is already served from `file->data`).
 *
 * @param file   File descriptor (unused).
 * @param buffer Output buffer (unused).
 * @param count  Requested byte count (unused).
 * @return `FS_READ_EOF` indicating no additional chunks remain.
 */
int fs_read(struct fs_file *file, char *buffer, int count) { (void)file; (void)buffer; (void)count; return FS_READ_EOF; }

/**
 * @brief Reports remaining unread bytes for custom httpd files (`0` since served in one buffer).
 *
 * @param file File descriptor (unused).
 * @return `0`.
 */
int fs_bytes_left(struct fs_file *file) { (void)file; return 0; }