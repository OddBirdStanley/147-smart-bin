# smartbin main component.
#
# camera, board, testpattern, arducam and secure_element are always required;
# the camera model and the secure element are chosen in code with #if on the
# Kconfig symbols, never here. espressif/mdns comes from idf_component.yml.
# www/index.html is the viewer page (lane L4); it is embedded as text.
idf_component_register(
    SRCS
        "app_main.c"
        "camera_task.c"
        "fps_meter.c"
        "frame_broker.c"
        "http_server.c"
        "mdns_svc.c"
        "mjpeg_fmt.c"
        "status.c"
        "status_json.c"
        "wifi.c"
    INCLUDE_DIRS "."
    REQUIRES
        camera
        board
        testpattern
        arducam
        secure_element
    PRIV_REQUIRES
        esp_app_format
        esp_event
        esp_http_server
        esp_netif
        esp_timer
        esp_wifi
        lwip
        nvs_flash
    EMBED_TXTFILES "www/index.html"
)
