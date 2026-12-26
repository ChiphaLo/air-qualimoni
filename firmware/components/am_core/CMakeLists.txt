idf_component_register(
    SRCS
        "src/am_app.c"
        "src/am_clock.c"
        "src/am_fwimg.c"
        "src/am_history.c"
        "src/am_level.c"
        "src/am_sensors.c"
        "src/am_settings.c"
        "src/am_store.c"
        "src/am_upload.c"
    INCLUDE_DIRS "include"
    REQUIRES sensirion)
