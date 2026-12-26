/**
 * @file bsp_power.c
 * @brief 累计电量计量（V1.7：纯软件，不接触 I2C / GPIO / EN# / FLAG#）
 *
 * 曾经这里是 AW9523B @0x58 的驱动：P0 输出 6 路 CH217A EN#，
 * P1 回读 7 路 FLAG#，并由 bsp_board 的 over_current_policy() 断电。
 * V1.7 起这些能力全部移除——端口电源由 CH637X PWREN# 组级控制，
 * 硬件限流由 CH217A 自主完成，ESP32 只读不控。
 *
 * 保留下来的只有基于 INA3221 采样值的 mAh 累加，以及 UI 长按重置。
 */

#include "bsp_power.h"
#include <string.h>

/* 浮点累加，避免小电流被取整成 0 */
static float s_charge_mah[BSP_PWR_PORT_ALL];

uint32_t bsp_power_charge_mah(int port)
{
    if (port < 0 || port >= BSP_PWR_PORT_ALL) return 0;
    return (uint32_t)s_charge_mah[port];
}

void bsp_power_seed_charge(int port, uint32_t mah)
{
    if (port >= 0 && port < BSP_PWR_PORT_ALL) s_charge_mah[port] = (float)mah;
}

void bsp_power_accumulate(const float current_ma[BSP_PWR_PORT_ALL], uint32_t dt_ms)
{
    if (!current_ma) return;
    for (int i = 0; i < BSP_PWR_PORT_ALL; i++) {
        if (current_ma[i] <= 0) continue;
        /* mAh += mA * ms / 3600000 */
        s_charge_mah[i] += current_ma[i] * (float)dt_ms / 3600000.0f;
    }
}

void bsp_power_reset_charge(int port)
{
    if (port < 0) {
        memset(s_charge_mah, 0, sizeof(s_charge_mah));
    } else if (port < BSP_PWR_PORT_ALL) {
        s_charge_mah[port] = 0.0f;
    }
}
