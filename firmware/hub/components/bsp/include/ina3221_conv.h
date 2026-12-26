#pragma once
/**
 * @file ina3221_conv.h
 * @brief INA3221 寄存器原始值 → 电压/电流/功率 的纯换算层
 *
 * 为什么单独抽成头文件：INA3221 的 shunt/bus 电压寄存器是「13 位二补码
 * 左对齐」格式，换算系数极易写错，且没有 CAL/功率寄存器可自查。这里放
 * 纯 C、无 ESP-IDF 依赖的换算，固件驱动与 host/test_ina3221_conv.c 共用
 * 同一份实现，改错一处会立刻被 PC 单测抓到。
 *
 * 寄存器格式（TI INA3221 datasheet, SBOS536B）：
 *   bit15     = sign
 *   bit14..3  = 12 位数据（D11..D0）
 *   bit2..0   = 保留，恒 0
 * 因此把 16 位寄存器整体当 int16_t 读出时，raw 已经是「数据 << 3」：
 *
 *   Shunt：ADC LSB 40 µV，满量程数据 0x0FFF=4095 → 4095×40µV = 163.8 mV，
 *          寄存器满量程 0x7FF8=32760 → 每 raw LSB = 163800/32760 = 5 µV
 *   Bus  ：ADC LSB  8 mV，满量程数据 0x0FFF=4095 → 4095×8mV = 32.76 V，
 *          寄存器满量程 0x7FF8=32760 → 每 raw LSB = 32760mV/32760 = 1 mV
 *
 * 这也是 INA3221 的便利之处：bus 寄存器的 int16_t 值直接就是 mV。
 * 注意 bus 输入电压硬件上限 26 V（寄存器满量程 32.76 V 留有裕量）。
 *
 * 10 mΩ 分流时：current_ma = vshunt_uv / 10 = raw × 5 / 10 = raw / 2，
 * 即 4 mA / ADC LSB（raw 低 3 位恒 0，步进 8），符合 V1.6「mA 级够用」。
 */

#include <stdint.h>

#define INA3221_SHUNT_UV_PER_LSB   5.0f    /* 40 µV / 8 */
#define INA3221_BUS_MV_PER_LSB     1.0f    /* 8 mV / 8  */
#define INA3221_RAW_FULLSCALE      32760   /* 0x7FF8 */
#define INA3221_RAW_LOW3_MASK      0xFFF8  /* 低 3 位保留，写限幅寄存器时须清零 */

typedef struct {
    float vshunt_uv;    /* 已扣除零点的分流电压，µV */
    float vbus_mv;      /* 母线电压，mV */
    float current_ma;   /* 电流，mA（负值为反向） */
    float power_mw;     /* 功率，mW */
} ina3221_conv_t;

/**
 * @brief 单通道换算
 * @param shunt_raw  Shunt Voltage Register 原值（int16_t 整体读出，勿右移 3 位）
 * @param bus_raw    Bus Voltage Register 原值（int16_t 整体读出，勿右移 3 位）
 * @param r_shunt_mohm 分流电阻，单位 mΩ（本板 10）
 * @param shunt_zero_raw 空载零点（与 shunt_raw 同单位），由 bsp_monitor_init() 标定
 */
static inline ina3221_conv_t ina3221_convert(int16_t shunt_raw,
                                             int16_t bus_raw,
                                             float   r_shunt_mohm,
                                             float   shunt_zero_raw)
{
    ina3221_conv_t o;
    o.vshunt_uv = ((float)shunt_raw - shunt_zero_raw) * INA3221_SHUNT_UV_PER_LSB;
    o.vbus_mv   = (float)bus_raw * INA3221_BUS_MV_PER_LSB;
    /* µV / mΩ = mA：I[A] = V[µV]×1e-6 / (R[mΩ]×1e-3) = V/R ×1e-3 A = V/R mA */
    o.current_ma = (r_shunt_mohm > 0.0f) ? (o.vshunt_uv / r_shunt_mohm) : 0.0f;
    /* mV × mA = µW → /1000 = mW */
    o.power_mw   = o.vbus_mv * o.current_ma / 1000.0f;
    return o;
}

/**
 * @brief 电流阈值(mA) → Critical/Warning 限幅寄存器编码
 *
 * 限幅寄存器与 Shunt Voltage Register 格式相同（13 位左对齐，低 3 位保留），
 * 阈值以 shunt voltage 表达：Vshunt[µV] = I[mA] × R[mΩ]，再除以 5 得 raw。
 * 超出满量程钳到 0x7FF8，负值钳到 0，最后清掉低 3 位。
 */
static inline uint16_t ina3221_current_limit_raw(float current_ma,
                                                 float r_shunt_mohm)
{
    float raw = current_ma * r_shunt_mohm / INA3221_SHUNT_UV_PER_LSB;
    if (raw < 0.0f)                       raw = 0.0f;
    if (raw > (float)INA3221_RAW_FULLSCALE) raw = (float)INA3221_RAW_FULLSCALE;
    return (uint16_t)((uint32_t)raw & INA3221_RAW_LOW3_MASK);
}
