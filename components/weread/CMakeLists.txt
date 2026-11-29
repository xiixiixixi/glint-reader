# 微信读书客户端：协议核心、平台无关流程、卡上缓存、设备联网与后台任务。
# WeRead client: protocol core, portable flows, on-card cache, device networking and worker.
idf_component_register(
    SRCS
        "wr_crypto.c"
        "wr_proto.c"
        "wr_text.c"
        "wr_mem.c"
        "wr_parse.c"
        "weread_client.c"
        "wr_store.c"
        "weread_net.c"
        "weread_worker.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES
        espressif__cjson
        esp_wifi
        esp_netif
        esp_event
        esp_http_client
        esp_timer
        esp_hw_support
        mbedtls
        nvs_flash
        lwip
        read_pico_transfer
        read_pico
)
