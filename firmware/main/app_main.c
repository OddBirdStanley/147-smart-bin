/*
 * app_main.c - smartbin firmware entry point.
 *
 * Order: NVS, board buses, secure element (optional, failure ignored),
 * camera capture task, WiFi (STA or AP fallback), mDNS, HTTP.
 * Only NVS, WiFi and HTTP start-up failures abort (and reboot); a missing
 * camera, bad bus pins or an absent secure element show up in the log and
 * in /api/status instead.
 */
#include <string.h>

#include "board.h"
#include "camera_task.h"
#include "esp_app_desc.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "http_server.h"
#include "mdns_svc.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "wifi.h"

#if CONFIG_SMARTBIN_SE_ENABLE
#include "secure_element.h"
#endif

static const char *TAG = "smartbin";

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition needs erasing (%s)", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void log_url(void)
{
    wifi_status_t w;
    wifi_get_status(&w);
    if (strcmp(w.mode, "ap") == 0) {
        ESP_LOGI(TAG, "Join the WiFi network \"%s\", then open http://%s/  (or http://%s.local/)",
                 w.ssid, w.ip, CONFIG_SMARTBIN_HOSTNAME);
    } else {
        ESP_LOGI(TAG, "Open http://%s.local/  or  http://%s/", CONFIG_SMARTBIN_HOSTNAME, w.ip);
    }
}

void app_main(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI(TAG, "%s %s, ESP-IDF %s, %s", app->project_name, app->version,
             esp_get_idf_version(), CONFIG_IDF_TARGET);

    init_nvs();

    esp_err_t err = board_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board_init: %s (continuing; check the wiring menu)", esp_err_to_name(err));
    }

#if CONFIG_SMARTBIN_SE_ENABLE
    err = se_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "secure element: %s (continuing without it)", esp_err_to_name(err));
    }
#else
    ESP_LOGI(TAG, "secure element support not built in");
#endif

    err = camera_task_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera task: %s (status will report it)", esp_err_to_name(err));
    }

    /* Without WiFi the device is unreachable: abort and reboot on failure. */
    ESP_ERROR_CHECK(wifi_start());

    err = mdns_svc_start(HTTP_SERVER_PORT);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS unavailable (%s); use the IP address", esp_err_to_name(err));
    }

    ESP_ERROR_CHECK(http_server_start());
    log_url();
}
