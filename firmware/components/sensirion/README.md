# Sensirion 官方驱动（原样打包）

| 目录内文件 | 上游仓库 | 提交 | 许可 |
|---|---|---|---|
| scd4x_i2c.[ch]、sensirion_common.[ch]、sensirion_i2c.[ch]、sensirion_i2c_hal.h、sensirion_config.h | Sensirion/embedded-i2c-scd4x | b52cebe | BSD-3-Clause |
| sps30_i2c.[ch] | Sensirion/embedded-i2c-sps30 | 2cae148 | BSD-3-Clause |
| sht4x_i2c.[ch] | Sensirion/embedded-i2c-sht4x | 1b6d714 | BSD-3-Clause |
| sgp41_i2c.[ch] | Sensirion/embedded-i2c-sgp41 | c9a981e | BSD-3-Clause |
| sensirion_gas_index_algorithm.[ch]（浮点版） | Sensirion/gas-index-algorithm | 2ef9f13 | BSD-3-Clause |

源文件未做修改。SGP41 仓库自带的公共文件版本较旧，这里统一用 SCD4x 仓库里的新版公共文件，四个驱动一起编译通过。

sensirion_i2c_hal.h 声明的总线读写与延时函数不在本组件里实现：固件由 components/board/sensirion_hal_esp.c 提供，
主机测试与模拟器由 tests/fake_bus.c 提供。
