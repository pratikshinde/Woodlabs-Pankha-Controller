idf_component_register(
    SRCS
        "main.c"
        "dac_mcp4725.c"
        "gpio_control.c"
        "nvs_settings.c"
        "waveform.c"
        "ir_remote.c"
        "wifi_ap.c"
        "web_server.c"
        "web_pages.c"
        "dns_server.c"
        "buzzer.c"
    INCLUDE_DIRS "."
)
