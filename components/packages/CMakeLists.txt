idf_component_register(
    SRCS
        "packages.cpp"
    INCLUDE_DIRS
        "include"
    # Paquets livres avec le firmware (dans le binaire : une mise a jour par un
    # ancien firmware, qui ignore les dossiers inconnus, les apporte quand meme)
    EMBED_TXTFILES
        "stock/freebox.json"
    REQUIRES
        json
    PRIV_REQUIRES
        ip_devices
        vfs
        esp_http_client
        esp_app_format
        mbedtls
        log
)
