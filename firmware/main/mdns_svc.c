/*
 * mdns_svc.c - see mdns_svc.h.
 *
 * The mdns component answers on the default STA and AP netifs (its
 * MDNS_PREDEF_NETIF_STA/AP options, on by default) and enables the ones
 * that already have an address when mdns_init() runs.
 */
#include "mdns_svc.h"

#include "esp_log.h"
#include "mdns.h"
#include "sdkconfig.h"

static const char *TAG = "mdns";

esp_err_t mdns_svc_start(uint16_t http_port)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mdns_init: %s", esp_err_to_name(err));
        return err;
    }
    err = mdns_hostname_set(CONFIG_SMARTBIN_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "hostname: %s", esp_err_to_name(err));
        return err;
    }
    mdns_instance_name_set("Smart bin");

    mdns_txt_item_t txt[] = {
        {"path", "/"},
        {"stream", "/stream"},
    };
    err = mdns_service_add(NULL, "_http", "_tcp", http_port, txt, sizeof(txt) / sizeof(txt[0]));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "service _http._tcp: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "advertising %s.local, _http._tcp port %u", CONFIG_SMARTBIN_HOSTNAME,
             (unsigned)http_port);
    return ESP_OK;
}
