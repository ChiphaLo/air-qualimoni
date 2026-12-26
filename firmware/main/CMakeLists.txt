idf_component_register(
    SRCS
        "app_main.c"
        "app_net.c"
        "app_ota.c"
        "app_ota_lan.c"
        "app_settings.c"
        "ui_backend_esp.c"
    INCLUDE_DIRS "."
    EMBED_FILES "ota_page.html"
    PRIV_REQUIRES
        am_core am_ui board
        nvs_flash esp_wifi esp_netif esp_event esp_http_client mbedtls
        esp_timer esp_app_format esp_hw_support
        app_update esp_http_server)
