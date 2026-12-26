#pragma once
/**
 * @file bsp_power.h
 * @brief 累计电量计量（V1.7 起为纯软件模块，不再控制任何硬件）
 *
 * 【V1.7 架构变更】
 * 用户决定 ESP32 只读、不干预端口电源：
 *   - 删除 AW9523B（16 位 I2C GPIO 扩展）及其全部 EN# / FLAG# 驱动；
 *   - 6 路 CH217A 的 EN# 由 CH637W 的 PWREN1#/2# 组级直驱，
 *     FLAG# 开漏线与到 OVCUR1#/2# 上报主机；
 *   - CH217A 的 1.5A 恒流限流 / 过温关断 / 自恢复完全由器件自主完成；
 *   - ESP32 不再有单口断电、重试、锁定、延迟上电等任何执行能力。
 *
 * 因此本文件只剩「累计电量」这一项纯内存累加，连 I2C 都不碰。
 * 文件名沿用 bsp_power 是为了不牵动 UI / 上位机 / 文档里已有的
 * bsp_power_charge_mah() 引用，不代表还有电源控制权。
 *
 * 端口电源状态请读 bsp_board_state() 的 hub.port[]（CH637W SMBus）；
 * 「疑似限流」只读提示请读同快照的 anomaly_mask（current_anomaly.h）。
 */

#include <stdbool.h>
#include <stdint.h>

#define BSP_PWR_USER_PORTS   6
#define BSP_PWR_PORT_ALL     6      /* V1.7：只计量 6 个用户口，7# 调试口不采样 */

/** 累计用电（mAh），用于 UI 的"累计电量" */
uint32_t bsp_power_charge_mah(int port);

/** 把瞬时电流累加进电量计数器，由采集任务按固定周期调用 */
void bsp_power_accumulate(const float current_ma[BSP_PWR_PORT_ALL], uint32_t dt_ms);

/** 长按"重置电量"时清零；port < 0 表示重置全部（UI 的"重置全部电量"） */
void bsp_power_reset_charge(int port);

/** 给累计电量设一个初值（演示数据用，真实板不调用） */
void bsp_power_seed_charge(int port, uint32_t mah);
