if(CONFIG_AGENT_FAKE_WIFI)
    set(wifi_src wifi_fake.c)
else()
    set(wifi_src wifi.c)
endif()

idf_component_register(
    SRCS main.c backoff.c board.c connection.c dns.c http.c identity.c lights.c portal.c server_check.c settings.c setup.c update.c ${wifi_src}
    INCLUDE_DIRS .
    PRIV_REQUIRES app_update esp_app_format esp_driver_gpio esp_driver_rmt esp_eth esp_event esp_http_client esp_http_server
                  esp_netif esp_timer esp_wifi http_parser lwip mbedtls monocypher nvs_flash
                  esp-tls tcp_transport
    EMBED_TXTFILES index.html)
