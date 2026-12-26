#pragma once
/**
 * @file bsp_monitor.h
 * @brief 端口电压/电流采集：INA3221 ×2（0x40 / 0x41），6 通道
 *
 * V1.6：产品定义收敛为「只采集与展示连接设备的电流」，测量点固定为
 * 6 个用户口，取消输入总电流与上行 VBUS 两个测量点。
 *
 *   通道   器件              片内通道   用户口
 *   ch0    INA3221 #0 @0x40   CH1       1#
 *   ch1    INA3221 #0 @0x40   CH2       2#
 *   ch2    INA3221 #0 @0x40   CH3       3#
 *   ch3    INA3221 #1 @0x41   CH1       4#
 *   ch4    INA3221 #1 @0x41   CH2       5#
 *   ch5    INA3221 #1 @0x41   CH3       6#
 *
 * 7# 口是 ESP32-S3 USB-Serial-JTAG 调试口，不对外供电、不参与采样。
 *
 * 换算（10 mΩ 分流，详见 ina3221_conv.h）：
 *   Shunt Voltage Register 13 位二补码左对齐 → 5 µV / raw LSB
 *   Bus   Voltage Register 13 位二补码左对齐 → 1 mV / raw LSB
 *   current_ma = vshunt_uv / 10 = raw / 2   → 4 mA / ADC LSB，±16.384 A
 *   power_mw   = vbus_mv × current_ma / 1000（无内部功率寄存器，软件算）
 *
 * 与 INA226 方案相比：无 CAL 寄存器、无功率寄存器、无 mux；
 * 两片直挂 I2C0，一轮全采样只要 2 次 I2C 事务。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BSP_MON_CH_NUM   6
#define BSP_MON_PORT_CH  6      /* 6 路全是用户口，与 CH_NUM 相同 */
#define BSP_MON_DEV_NUM  2      /* INA3221 片数 */

typedef struct {
    float    vbus_mv;
    float    current_ma;
    float    power_mw;
    bool     valid;             /* false 时 UI 应显示 "--"，不要显示 0.00A */
} mon_sample_t;

esp_err_t bsp_monitor_init(void);

/**
 * @brief 读全部 6 路：每片 1 次 12 B block read，共 2 次 I2C 事务
 *        单片失效只影响其 3 个通道，其余照常出数（valid=false 标记失效）。
 */
esp_err_t bsp_monitor_read_all(mon_sample_t out[BSP_MON_CH_NUM]);

/** 只读某一路（波形页用，仍是 1 次 block read 但只换算单通道） */
esp_err_t bsp_monitor_read_one(int ch, mon_sample_t *out);

/**
 * @brief 导出 I2C0 总线句柄（转调 bsp_i2c0_handle）。
 *        V1.9 起 I2C0 上还有触摸（0x3B），新器件请直接用 `bsp_i2c.h`，
 *        不要从这里绕。
 */
esp_err_t bsp_monitor_get_bus(void **bus);

/** 供校准/调试使用的原始值（shunt 未扣零点） */
esp_err_t bsp_monitor_read_raw(int ch, int16_t *shunt_raw, int16_t *bus_raw);

/** 某片 INA3221 是否在线（厂商 ID 校验 + 配置回读通过），dev = 0/1 */
bool bsp_monitor_dev_present(int dev);

/** 某通道空载零点偏移，单位与 shunt_raw 相同；未标定时返回 0 */
float bsp_monitor_zero_offset(int ch);

/**
 * @brief 手动做一次空载零点校准并保存到 NVS
 *        调用前必须断开除 ESP32 外的所有 USB 设备；任一通道仍有>50mA负载
 *        或读取失败会整体中止，不覆盖已有零点。成功后立即使用并持久化。
 */
esp_err_t bsp_monitor_zero_calibrate(void);

/**
 * @brief 读 Mask/Enable(0x0F) 的告警 flag
 *        仅在 CONFIG_BSP_MON_ALERT_LIMITS=y 时有意义。
 *        注意：读该寄存器本身会清除已锁存的 flag，属于「读即清」。
 */
esp_err_t bsp_monitor_get_alert_flags(int dev, uint16_t *flags);
