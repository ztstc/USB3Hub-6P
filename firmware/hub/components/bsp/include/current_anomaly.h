#pragma once
/**
 * @file current_anomaly.h
 * @brief 只读「疑似限流」推断层（纯 C，无任何 ESP-IDF / 硬件依赖）
 *
 * V1.7 架构变更：ESP32 不再控制任何端口电源，AW9523B 与单口 FLAG# 回读
 * 全部取消。CH217A 的恒流限流 / 过温关断 / 自恢复由器件自主完成，
 * EN# 由 CH637W 的 PWREN1#/2# 组级直驱，FLAG# 开漏线与到 OVCUR1#/2#
 * 上报主机。ESP32 只剩下"看"的能力。
 *
 * 本模块只是把 INA3221 的逐口电流/电压换算成一个 **只读提示位**：
 * 它不是 FLAG# 硬证据，不触发任何断电、重试、锁定或上电延迟动作。
 * UI 必须标注「疑似」，不能写成「过流」或「已断电」。
 *
 * 判据（物理依据：CH217A 进入恒流限流时输出电流被钳在 ISET=1.5A，
 * 同时该口 VBUS 被负载拉低）：
 *   1) 该口电流 >= ANOMALY_NEAR_MA（贴着硬件限流点）
 *   2) 该口 VBUS 相对"健康口基准"低 >= ANOMALY_VDROP_MV
 *   3) 连续 ANOMALY_CONFIRM_CNT 次命中才置位，连续 CLEAR_CNT 次正常才清除
 *
 * 基准取"电流未贴近限流点的口里 VBUS 最高者"；若所有口都在大电流，
 * 退化为全部有效口的最高 VBUS。这样整机输入压降（6 口一起低）不会
 * 产生相对压降，避免把预算超限误报成单口限流——那种情况由
 * bsp_state_t.budget_alarm 单独承担。
 *
 * 与 ina3221_conv.h 一样，固件与 host 单测共用这一份实现。
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define ANOMALY_PORT_NUM       6

/* CH217A ISET 决定的硬件限流点，只读参考值，软件不可改 */
#define ANOMALY_ILIM_MA        1500
/* 达到 90% 视为"贴着限流点"。留 10% 余量是因为恒流钳位值有离散性 */
#define ANOMALY_NEAR_MA        1350
/* 相对健康口的压降门限：150mV 明显大于 6A 满载时板内 20~40mV 的主干压降 */
#define ANOMALY_VDROP_MV       150
/* VBUS 低于此值视为无效读数（未插设备 / 芯片失联），不参与基准也不报警 */
#define ANOMALY_VBUS_MIN_MV    3000
/* 5Hz 采样：3 次 ≈ 600ms 去抖，与旧 FLAG# 判据同量级 */
#define ANOMALY_CONFIRM_CNT    3
#define ANOMALY_CLEAR_CNT      3

typedef struct {
    float current_ma;
    float vbus_mv;
    bool  valid;          /* INA3221 该片失联 / 未标定时为 false，必须不报警 */
} anomaly_sample_t;

typedef struct {
    uint8_t  hit[ANOMALY_PORT_NUM];      /* 连续命中计数 */
    uint8_t  clr[ANOMALY_PORT_NUM];      /* 连续正常计数 */
    uint8_t  state;                      /* bit0~5：各口"疑似限流" */
    uint16_t peak_ma[ANOMALY_PORT_NUM];  /* 本次事件峰值电流，供故障页展示 */
    uint16_t vbus_ref_mv;                /* 本次健康基准，便于日志/校准 */
} anomaly_ctx_t;

static inline void anomaly_reset(anomaly_ctx_t *ctx)
{
    if (ctx) memset(ctx, 0, sizeof(*ctx));
}

static inline uint16_t anomaly_clamp_u16(float v)
{
    if (v <= 0.0f) return 0;
    if (v >= 65535.0f) return 65535;
    return (uint16_t)v;
}

/**
 * 喂入一轮 6 路采样，返回 bit0~5 的「疑似限流」只读掩码。
 * 只更新 ctx 内存，不访问任何总线、不调用任何执行器 API。
 */
static inline uint8_t anomaly_eval(anomaly_ctx_t *ctx,
                                   const anomaly_sample_t s[ANOMALY_PORT_NUM])
{
    if (!ctx || !s) return 0;

    /* 1) 健康基准：优先在"电流未贴近限流点"的口里取最高 VBUS */
    float ref = 0.0f;
    bool  have_quiet = false;
    for (int i = 0; i < ANOMALY_PORT_NUM; i++) {
        if (!s[i].valid || s[i].vbus_mv < ANOMALY_VBUS_MIN_MV) continue;
        if (s[i].current_ma >= ANOMALY_NEAR_MA) continue;
        if (!have_quiet || s[i].vbus_mv > ref) {
            ref = s[i].vbus_mv;
            have_quiet = true;
        }
    }
    /* 2) 所有口都在大电流时退化为全部有效口的最高 VBUS */
    if (!have_quiet) {
        for (int i = 0; i < ANOMALY_PORT_NUM; i++) {
            if (!s[i].valid || s[i].vbus_mv < ANOMALY_VBUS_MIN_MV) continue;
            if (s[i].vbus_mv > ref) ref = s[i].vbus_mv;
        }
    }
    ctx->vbus_ref_mv = anomaly_clamp_u16(ref);

    /* 3) 逐口去抖 + 磁滞 */
    for (int i = 0; i < ANOMALY_PORT_NUM; i++) {
        uint8_t bit = (uint8_t)(1u << i);
        bool suspect = s[i].valid &&
                       s[i].vbus_mv >= ANOMALY_VBUS_MIN_MV &&
                       s[i].current_ma >= ANOMALY_NEAR_MA &&
                       (ref - s[i].vbus_mv) >= (float)ANOMALY_VDROP_MV;

        if (suspect) {
            ctx->clr[i] = 0;
            if (ctx->hit[i] < ANOMALY_CONFIRM_CNT) ctx->hit[i]++;
            if (ctx->hit[i] >= ANOMALY_CONFIRM_CNT) {
                ctx->state |= bit;
                uint16_t cur = anomaly_clamp_u16(s[i].current_ma);
                if (cur > ctx->peak_ma[i]) ctx->peak_ma[i] = cur;
            }
        } else {
            ctx->hit[i] = 0;
            if (ctx->clr[i] < ANOMALY_CLEAR_CNT) ctx->clr[i]++;
            if (ctx->clr[i] >= ANOMALY_CLEAR_CNT) {
                ctx->state &= (uint8_t)~bit;
                ctx->peak_ma[i] = 0;
            }
        }
    }
    return ctx->state;
}
