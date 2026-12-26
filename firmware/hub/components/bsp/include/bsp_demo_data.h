#pragma once
/**
 * @file bsp_demo_data.h
 * @brief 演示数据源（**只在 demo 板上编译**）
 *
 * 为什么需要它：
 *   OSPTEK demo 板上没有 INA3221（测不到电流）也没有 CH637（测不到端口速率），
 *   但 GUI 验证恰恰需要这些数字才有东西可看。没有数据时 6 个端口格全是
 *   "--"、波形页一条曲线都没有、性能页全空 —— 那样只能验证"屏能亮"，
 *   验证不了版式与交互。
 *
 * ⚠ 必须遵守的两条底线：
 *   ① **数据必须能被辨认是假的**。屏上要有明确标识（状态栏写「演示数据」），
 *      否则以后有人看到这张屏会以为真的测到了 1.2A 电流。
 *   ② **不能污染真实板代码路径**。整个模块按 CONFIG_BSP_BOARD_OSPTEK
 *      条件编译，真实板上根本不存在这些代码。
 *
 * 数据形态刻意做成"看得出是在动"：
 *   · 每个端口有固定的基础电流（模拟不同设备的功耗档）
 *   · 叠加缓慢起伏 + 小幅抖动（波形页才看得出曲线形状）
 *   · 5# 口偶尔触发"疑似限流"，让异常提示页有内容可看
 */

#include <stdbool.h>
#include <stdint.h>

/** 本板是否使用演示数据（demo 板 = true，真实板 = false） */
bool bsp_demo_data_active(void);

/**
 * @brief 取一帧模拟采样（6 通道），并回填速率与功率。
 *
 * 由 bsp_board.c 的慢通道调用，写到 s_state 里，
 * 之后的波形历史、电量累计、UI 全部自动跟着走 ——
 * 不需要在 UI 层再写一套假的。
 *
 * @param mon    输出：6 通道电压电流
 * @param rx_bps 输出：6 通道下载速率（B/s）
 * @param tx_bps 输出：6 通道上传速率（B/s）
 * @param anomaly_mask 输出：疑似限流位图
 * @param peak_ma      输出：各口事件峰值
 */
void bsp_demo_data_frame(void *mon_out, uint32_t *rx_bps, uint32_t *tx_bps,
                         uint8_t *anomaly_mask, uint16_t *peak_ma);

/**
 * @brief 模拟电量的**初值**（mAh）。
 *
 * 为什么只给初值、不做累计：
 *   累计由 bsp_power_accumulate() 统一负责（它读的是同一帧电流）。
 *   这里若再累加一次，数值会翻倍 —— 而且翻倍是"看起来正常"的错误，
 *   比显示 0 更难发现。
 */
uint32_t bsp_demo_data_charge_init(int port);

/** 模拟的上行链路速率（状态栏徽标用） */
int bsp_demo_data_upstream_speed(void);

/**
 * @brief 某个口的模拟握手速率（hub_speed_t 的整数值）。
 *
 * 每个口给不同的速率是**有意的**：端口页要能一眼看出
 * "5G 硬盘盒 / 480M 手机 / 12M 声卡 / 空闲 / 1.5M 键鼠" 的差别，
 * 全部一样的话版式验证没意义。
 */
int bsp_demo_data_port_speed(int port);
