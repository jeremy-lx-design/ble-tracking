#include "netguard.h"

#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "node_config.h"
#include "jcl_no_heap.h"

static const char *TAG = "netguard";

static node_net_t s_good;
static bool s_have_good, s_trial, s_online;
static int64_t s_deadline_us;
static esp_timer_handle_t s_timer;

static void revert(void *arg)
{
    if (!s_trial) return;
    ESP_LOGW(TAG, "new network settings never reached the server: reverting to \"%s\"", s_good.ssid);
    node_config_net_restore(&s_good);
    esp_restart();
}

void netguard_start(void)
{
    node_net_t cur;
    node_config_net_get(&cur);
    s_have_good = node_config_net_good(&s_good);
    if (!cur.ssid[0] || !s_have_good || memcmp(&cur, &s_good, sizeof(cur)) == 0) {
        return; /* nothing to fall back to, or nothing changed */
    }
    const esp_timer_create_args_t ta = { .callback = revert, .name = "netguard" };
    if (esp_timer_create(&ta, &s_timer) != ESP_OK) return;
    s_trial = true;
    s_deadline_us = esp_timer_get_time() + (int64_t)NETGUARD_TRIAL_S * 1000000;
    esp_timer_start_once(s_timer, (uint64_t)NETGUARD_TRIAL_S * 1000000);
    ESP_LOGI(TAG, "trying new network settings (\"%s\"), %d s to reach the server", cur.ssid, NETGUARD_TRIAL_S);
}

void netguard_on_online(void)
{
    if (s_online) return;
    s_online = true;
    if (s_trial) {
        esp_timer_stop(s_timer);
        s_trial = false;
        ESP_LOGI(TAG, "new network settings work");
    }
    node_net_t cur;
    node_config_net_get(&cur);
    if (!s_have_good || memcmp(&cur, &s_good, sizeof(cur)) != 0) {
        node_config_net_set_good(&cur);
        s_good = cur;
        s_have_good = true;
    }
}

int netguard_trial_left_s(void)
{
    if (!s_trial) return 0;
    int64_t left = (s_deadline_us - esp_timer_get_time()) / 1000000;
    return left > 0 ? (int)left : 0;
}
