#include "jcl_esp_base.h"

#include <stdio.h>

#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "jcl_no_heap.h"

static char s_id[13];
static esp_timer_handle_t s_reboot_timer;

static void reboot_cb(void *arg)
{
    esp_restart();
}

void jcl_esp_base_init(void)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    snprintf(s_id, sizeof(s_id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    const esp_timer_create_args_t ta = { .callback = reboot_cb, .name = "reboot" };
    esp_timer_create(&ta, &s_reboot_timer);
}

const char *jcl_device_id(void)
{
    return s_id;
}

void jcl_reboot_later(int ms)
{
    esp_timer_stop(s_reboot_timer);
    esp_timer_start_once(s_reboot_timer, (uint64_t)ms * 1000);
}
