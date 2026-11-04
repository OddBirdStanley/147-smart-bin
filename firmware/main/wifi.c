/*
 * wifi.c - see wifi.h.
 *
 * STA first when an SSID is configured. If no address within
 * CONFIG_SMARTBIN_WIFI_STA_TIMEOUT_S, STA is stopped and the SoftAP starts
 * (until the next reboot). Once STA has joined, a dropped connection is
 * retried in the background; it does not fall back to AP.
 *
 * WiFi settings come only from Kconfig (sdkconfig.secrets): storage is RAM,
 * so nothing is written to NVS.
 */
#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "sdkconfig.h"

static const char *TAG = "wifi";

/* Build-time checks on the Kconfig strings (sizeof includes the NUL). */
_Static_assert(sizeof(CONFIG_SMARTBIN_HOSTNAME) >= 2 && sizeof(CONFIG_SMARTBIN_HOSTNAME) <= 33,
               "SMARTBIN_HOSTNAME must be 1-32 characters");
_Static_assert(sizeof(CONFIG_SMARTBIN_WIFI_STA_SSID) <= 33,
               "SMARTBIN_WIFI_STA_SSID is longer than 32 bytes");
_Static_assert(sizeof(CONFIG_SMARTBIN_WIFI_STA_PASSWORD) <= 65,
               "SMARTBIN_WIFI_STA_PASSWORD is longer than 64 bytes");
_Static_assert(sizeof(CONFIG_SMARTBIN_WIFI_AP_PASSWORD) == 1 ||
               (sizeof(CONFIG_SMARTBIN_WIFI_AP_PASSWORD) >= 9 &&
                sizeof(CONFIG_SMARTBIN_WIFI_AP_PASSWORD) <= 64),
               "SMARTBIN_WIFI_AP_PASSWORD must be empty (open AP) or 8-63 characters (WPA2)");
#if CONFIG_SMARTBIN_WIFI_AP_SSID_APPEND_MAC
_Static_assert(sizeof(CONFIG_SMARTBIN_WIFI_AP_SSID) - 1 + 4 <= 32,
               "SMARTBIN_WIFI_AP_SSID plus the 4-digit MAC suffix is longer than 32 bytes");
#else
_Static_assert(sizeof(CONFIG_SMARTBIN_WIFI_AP_SSID) >= 2 && sizeof(CONFIG_SMARTBIN_WIFI_AP_SSID) <= 33,
               "SMARTBIN_WIFI_AP_SSID must be 1-32 bytes");
#endif

#define EV_GOT_IP ((EventBits_t)1u)
#define RECONNECT_DELAY_US (2 * 1000 * 1000)

typedef enum {
    MODE_OFF,
    MODE_STA,
    MODE_AP,
} net_mode_t;

static EventGroupHandle_t s_events;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static esp_timer_handle_t s_retry_timer;
static volatile bool s_reconnect;
static volatile bool s_sta_has_ip;
static volatile net_mode_t s_mode = MODE_OFF;
static char s_ap_ssid[33];

static void retry_cb(void *arg)
{
    (void)arg;
    if (s_reconnect) {
        esp_err_t err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGD(TAG, "esp_wifi_connect: %s", esp_err_to_name(err));
        }
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            if (s_reconnect) {
                esp_wifi_connect();
            }
            break;
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *d = data;
            s_sta_has_ip = false;
            xEventGroupClearBits(s_events, EV_GOT_IP);
            if (s_reconnect) {
                ESP_LOGW(TAG, "not connected to \"%s\" (reason %d), retrying",
                         CONFIG_SMARTBIN_WIFI_STA_SSID, d != NULL ? (int)d->reason : -1);
                esp_timer_stop(s_retry_timer); /* ESP_ERR_INVALID_STATE if idle: fine */
                esp_timer_start_once(s_retry_timer, RECONNECT_DELAY_US);
            }
            break;
        }
        case WIFI_EVENT_AP_STACONNECTED: {
            const wifi_event_ap_staconnected_t *e = data;
            ESP_LOGI(TAG, "phone/PC joined the AP: " MACSTR, MAC2STR(e->mac));
            break;
        }
        case WIFI_EVENT_AP_STADISCONNECTED: {
            const wifi_event_ap_stadisconnected_t *e = data;
            ESP_LOGI(TAG, "left the AP: " MACSTR, MAC2STR(e->mac));
            break;
        }
        default:
            break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "joined \"%s\", IP " IPSTR, CONFIG_SMARTBIN_WIFI_STA_SSID, IP2STR(&e->ip_info.ip));
        s_sta_has_ip = true;
        xEventGroupSetBits(s_events, EV_GOT_IP);
    }
}

static void copy_bounded(uint8_t *dst, size_t dst_size, const char *src)
{
    size_t n = strlen(src);
    if (n > dst_size) {
        n = dst_size;
    }
    memcpy(dst, src, n);
}

static bool try_sta(void)
{
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL) {
        ESP_LOGE(TAG, "cannot create the STA netif");
        return false;
    }
    esp_err_t err = esp_netif_set_hostname(s_sta_netif, CONFIG_SMARTBIN_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "set hostname: %s", esp_err_to_name(err));
    }

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    copy_bounded(wc.sta.ssid, sizeof(wc.sta.ssid), CONFIG_SMARTBIN_WIFI_STA_SSID);
    copy_bounded(wc.sta.password, sizeof(wc.sta.password), CONFIG_SMARTBIN_WIFI_STA_PASSWORD);
    /* With a password, refuse anything weaker than WPA2 (no WEP/WPA downgrade). */
    wc.sta.threshold.authmode =
        (CONFIG_SMARTBIN_WIFI_STA_PASSWORD[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) {
        ESP_LOGE(TAG, "STA config rejected");
        return false;
    }
    s_reconnect = true;
    ESP_LOGI(TAG, "joining \"%s\" (timeout %d s)", CONFIG_SMARTBIN_WIFI_STA_SSID,
             CONFIG_SMARTBIN_WIFI_STA_TIMEOUT_S);
    if (esp_wifi_start() != ESP_OK) {
        s_reconnect = false;
        return false;
    }
    EventBits_t bits = xEventGroupWaitBits(s_events, EV_GOT_IP, pdFALSE, pdTRUE,
                                           pdMS_TO_TICKS(CONFIG_SMARTBIN_WIFI_STA_TIMEOUT_S * 1000));
    if (bits & EV_GOT_IP) {
        s_mode = MODE_STA;
        return true;
    }

    ESP_LOGW(TAG, "could not join \"%s\" within %d s; starting the bin's own access point",
             CONFIG_SMARTBIN_WIFI_STA_SSID, CONFIG_SMARTBIN_WIFI_STA_TIMEOUT_S);
    s_reconnect = false;
    esp_timer_stop(s_retry_timer);
    esp_wifi_disconnect();
    esp_wifi_stop();
    return false;
}

static esp_err_t start_ap(void)
{
    uint8_t mac[6] = {0};
    int n;
#if CONFIG_SMARTBIN_WIFI_AP_SSID_APPEND_MAC
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    n = snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s%02X%02X", CONFIG_SMARTBIN_WIFI_AP_SSID, mac[4], mac[5]);
#else
    n = snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s", CONFIG_SMARTBIN_WIFI_AP_SSID);
#endif
    if (n < 0 || (size_t)n >= sizeof(s_ap_ssid)) {
        return ESP_ERR_INVALID_SIZE; /* ruled out by the static asserts */
    }

    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        ESP_LOGE(TAG, "cannot create the AP netif");
        return ESP_FAIL;
    }

    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    size_t ssid_len = strlen(s_ap_ssid);
    memcpy(wc.ap.ssid, s_ap_ssid, ssid_len);
    wc.ap.ssid_len = (uint8_t)ssid_len;
    wc.ap.channel = CONFIG_SMARTBIN_WIFI_AP_CHANNEL;
    wc.ap.max_connection = CONFIG_SMARTBIN_WIFI_AP_MAX_STA;
    const bool open_ap = (CONFIG_SMARTBIN_WIFI_AP_PASSWORD[0] == '\0');
    if (open_ap) {
        wc.ap.authmode = WIFI_AUTH_OPEN;
    } else {
        copy_bounded(wc.ap.password, sizeof(wc.ap.password), CONFIG_SMARTBIN_WIFI_AP_PASSWORD);
        wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    }
    wc.ap.pmf_cfg.required = false;

    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "set AP mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &wc), TAG, "AP config");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start AP");
    s_mode = MODE_AP;

    ESP_LOGI(TAG, "access point \"%s\" up on channel %d", s_ap_ssid, CONFIG_SMARTBIN_WIFI_AP_CHANNEL);
    if (open_ap) {
        ESP_LOGW(TAG, "**************************************************************");
        ESP_LOGW(TAG, "* The access point \"%s\" is OPEN (no password).", s_ap_ssid);
        ESP_LOGW(TAG, "* Anyone in range can join it and watch the camera.");
        ESP_LOGW(TAG, "* Set CONFIG_SMARTBIN_WIFI_AP_PASSWORD in sdkconfig.secrets.");
        ESP_LOGW(TAG, "**************************************************************");
    }
    return ESP_OK;
}

esp_err_t wifi_start(void)
{
    s_events = xEventGroupCreate();
    if (s_events == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    const esp_timer_create_args_t targs = {
        .callback = retry_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_retry",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&targs, &s_retry_timer), TAG, "retry timer");

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL),
                        TAG, "wifi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL),
                        TAG, "ip events");

    if (CONFIG_SMARTBIN_WIFI_STA_SSID[0] != '\0') {
        if (try_sta()) {
            return ESP_OK;
        }
    } else {
        ESP_LOGI(TAG, "no STA SSID configured (sdkconfig.secrets); access point only");
    }
    return start_ap();
}

void wifi_get_status(wifi_status_t *out)
{
    memset(out, 0, sizeof(*out));
    esp_netif_t *netif = NULL;
    switch (s_mode) {
    case MODE_STA:
        out->mode = "sta";
        snprintf(out->ssid, sizeof(out->ssid), "%s", CONFIG_SMARTBIN_WIFI_STA_SSID);
        out->connected = s_sta_has_ip;
        netif = s_sta_netif;
        if (out->connected) {
            int rssi = 0;
            if (esp_wifi_sta_get_rssi(&rssi) == ESP_OK) {
                out->rssi_valid = true;
                out->rssi = rssi;
            }
        }
        break;
    case MODE_AP:
        out->mode = "ap";
        snprintf(out->ssid, sizeof(out->ssid), "%s", s_ap_ssid);
        out->connected = true;
        netif = s_ap_netif;
        break;
    default:
        out->mode = "off";
        break;
    }
    esp_netif_ip_info_t ip = {0};
    if (netif == NULL || esp_netif_get_ip_info(netif, &ip) != ESP_OK) {
        memset(&ip, 0, sizeof(ip));
    }
    snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
}
