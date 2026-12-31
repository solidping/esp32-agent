if(CONFIG_AGENT_FAKE_WIFI)
    set(network_src wifi_fake.c dns.c)
elseif(CONFIG_AGENT_ETHERNET)
    set(network_src ethernet.c mdns.c mdns_message.c)
else()
    set(network_src wifi.c dns.c)
endif()

idf_component_register(
    SRCS main.c allow_list.c backoff.c board.c check.c check_dns.c check_http.c check_icmp.c check_tcp.c checks.c config.c
         connection.c dial.c dns_message.c http.c identity.c lights.c name.c payload.c portal.c relay.c relay_message.c report.c server_check.c
         session.c settings.c setup.c start.c update.c url.c ${network_src}
    INCLUDE_DIRS .
    PRIV_REQUIRES app_update bootloader_support cjson esp_app_format esp_driver_gpio esp_driver_rmt esp_eth esp_event esp_http_client esp_http_server
                  esp_netif esp_timer esp_wifi http_parser lwip mbedtls monocypher nvs_flash
                  esp-tls tcp_transport
    EMBED_TXTFILES index.html)
