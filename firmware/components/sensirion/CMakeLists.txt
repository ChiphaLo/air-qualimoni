idf_component_register(
    SRCS
        "src/sensirion_common.c"
        "src/sensirion_i2c.c"
        "src/scd4x_i2c.c"
        "src/sgp41_i2c.c"
        "src/sht4x_i2c.c"
        "src/sps30_i2c.c"
        "src/sensirion_gas_index_algorithm.c"
    INCLUDE_DIRS "include")

# 第三方源码原样保留，不为它调整告警
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-parameter)
