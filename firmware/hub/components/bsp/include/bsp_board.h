#pragma once
/**
 * @file bsp_board.h
 * @brief 板级初始化与统一状态快照（V1.7：只读观测架构）
 *
 * 调用顺序：bsp_monitor_init() 先建 I2C0 总线（INA3221×2），
 * 随后 bsp_hub_init() 用 I2C1 读 CH637W SMBus。bsp_board_init()
 * 已按正确顺序编排，业务代码直接调它即可。
 *
 * 【V1.7】不再有 bsp_power_init()、不再逐口上电：
 * 端口电源由 CH637W 的 PWREN1#/2# 组级直驱 CH217A EN#，
 * 主机离线时的端口断电语义由 CH637W 自身决定，MCU 不干预。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "bsp_hub.h"
#include "bsp_monitor.h"
#include "bsp_power.h"

/* 系统自身功耗估算（含 WiFi、屏背光）。
 * V1.6 起不再计入 total_w，仅用于输入预算告警的电流估算折算：
 * 3.6W / 5V ≈ 0.72A。V1.7 起该告警也纯展示，不触发任何动作。 */
#define BSP_SYS_BASE_W   3.6f

/* CH217A ISET 电阻决定的单口硬件限流点，只读常量。
 * 软件既不能改它，也不再据此断电；仅用于 UI 文案与异常推断的
 * ANOMALY_NEAR_MA 参考（见 current_anomaly.h）。 */
#define BSP_PORT_ILIM_A  1.5f
/* 整机输入预算（5V/2~6A 适配器，留 0.5A 给系统），只读估算门限 */
#define BSP_INPUT_BUDGET_A  5.5f

typedef struct {
    hub_status_t  hub;
    mon_sample_t  mon[BSP_MON_CH_NUM];   /* V1.6：ch0~5 用户口，共 6 路 */
    uint8_t       anomaly_mask;          /* V1.7：bit0~5「疑似限流」只读推断，取代旧 fault_mask */
    uint16_t      anomaly_peak_ma[BSP_MON_CH_NUM];  /* 各口事件峰值，供故障页展示 */
    uint16_t      anomaly_vbus_ref_mv;   /* 本次健康基准电压 */
    uint8_t       ovc_mask;              /* bit0~5（显示口顺序）：VBUS 掉到 0V 后锁存的过流保护提示 */
    float         total_w;               /* 6 口设备合计功率，等于 port_w（保留字段名兼容上位机/日志） */
    float         port_w;                /* 6 口设备合计功率 */
    bool          budget_alarm;          /* 估算判据：6 口合计电流 + 系统估算 > 5.5A，纯展示 */
    uint32_t      uptime_s;
} bsp_state_t;

esp_err_t bsp_board_init(void);

/** 启动采集任务：5Hz 状态 / 2Hz 速率 / 5Hz 电压电流 / 只读异常推断 */
esp_err_t bsp_board_start(void);

const bsp_state_t *bsp_board_state(void);

/** UI 长按「重置全部电量」；V1.7 起这是固件唯一保留的写操作，且只动 RAM */
esp_err_t bsp_board_reset_charge(void);
/** 清除软件锁存的过流保护提示，允许重新检测。硬件锁存仍需复位 CH637。 */
void bsp_board_reset_ovc(void);
