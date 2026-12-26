/**
 * @file hostlink.h
 * @brief 上位机链路：USB CDC（USB-Serial-JTAG）上的 NDJSON 双向协议
 *
 * 协议定义见 docs/上位机协议规范.md（V1.0）。
 *
 * 为什么不用 TCP：CDC 不依赖 WiFi，没配网也能下发 SSID/密码；USB SOF
 * 本身就是主机在线判据；上位机开机自启后枚举 COM 口即可连上，无需 mDNS。
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HOSTLINK_HOST_MAX   32
#define HOSTLINK_LINE_MAX   2048
#define HOSTLINK_PROTO_VERSION 2

/** 上位机遥测快照（只保留 UI 真正要用的字段） */
typedef struct {
    bool     online;        /* USB 已连接 且 metrics 未超时 */
    bool     usb;           /* USB SOF 在线（物理插入 + 主机供电） */
    bool     has_metrics;   /* 是否收到过至少一帧 metrics */

    uint32_t seq;           /* 最近一帧 metrics 的序号 */
    uint32_t last_rx_ms;    /* 最近一帧 metrics 的本机 tick(ms) */
    uint32_t rx_frames;     /* 累计收到帧数 */
    uint32_t drop_frames;   /* 累计丢弃帧数（非 JSON / 超长 / 解析失败） */

    /* hello 上报的信息 */
    char     host[HOSTLINK_HOST_MAX];
    char     ip[16];
    char     bcast[16];
    char     agent[16];
    uint8_t  mac[6];
    bool     has_mac;

    /* DeepSeek API 余额（由上位机查询后随 metrics 带下来） */
    bool     ds_configured;
    bool     ds_ok;
    float    ds_balance;
    char     ds_currency[8];
    char     ds_error[40];

    /* P2 性能页四个仪表的数据源 */
    char cpu_model[48];      /* 上位机 metrics.cpu.model */
    struct {
        float usage;        /* % */
        int   temp;         /* °C，0 表示无传感器 */
        float freq_mhz;
    } cpu;
    char gpu_model[48];      /* 上位机 metrics.gpu[0].name */
    struct {
        bool  present;
        float usage;        /* % */
        int   temp;
        int   mem_total_mb;
        int   mem_used_mb;
    } gpu;
    struct {
        float total_gb;
        float used_gb;
        float percent;
    } ram;
    struct {
        float up_mbps;
        float down_mbps;
    } net;
    /* 音乐页：由上位机 media 线程推送，HID 每秒约 5 帧 */
    bool     music_has;
    bool     music_playing;
    int      music_progress;
    char     music_title[160];
    char     music_artist[128];
    char     music_lyric[192];
    char     music_next[192];
    uint8_t  music_spec[24];
    uint32_t music_seq;
    uint32_t music_rx_ms;
    int      ota_status;     /* 0 无 / 1 进入升级模式 / 2 上传中 / 3 校验 / 4 成功 / 5 失败 */
    int      ota_progress;   /* 0..100 */
} hostlink_state_t;

/**
 * @brief 初始化 USB CDC 链路并启动收发任务
 *
 * 必须在 netwifi_init() / wol_init() 之后调用（cfg 帧会用到它们）。
 * 重复调用安全。
 */
esp_err_t hostlink_init(void);

/** @brief 只读快照，供 UI 轮询（内部加锁拷贝，返回指针生命周期为静态） */
const hostlink_state_t *hostlink_state(void);

/** @brief 上位机是否在线（USB 已连接 且 6s 内有 metrics） */
bool hostlink_is_online(void);
bool hostlink_usb_bus_active(void);

/** @brief 是否有可用的性能数据（UI 决定显示真值还是"无数据"） */
bool hostlink_has_metrics(void);

/**
 * @brief 发送一帧 JSON（自动补 '\n'），线程安全
 *
 * @param json 不含换行的单行 JSON
 */
esp_err_t hostlink_send(const char *json);

/**
 * @brief 发送 cmd 帧（关机 / 重启 / 睡眠 / 锁屏）
 *
 * @param op        shutdown | reboot | sleep | lock
 * @param delay_s   PC 侧延迟执行秒数（保证 ack 先到）
 * @param id_out    可选，回填本次请求 id，用于匹配 ack
 * @param cap       id_out 容量，建议 >= 16
 */
esp_err_t hostlink_send_cmd(const char *op, int delay_s, char *id_out, size_t cap);

/** @brief 注册 ack 回调（PC 回复 cmd 结果时触发） */
typedef void (*hostlink_ack_cb_t)(const char *id, bool ok, const char *err);
void hostlink_set_ack_cb(hostlink_ack_cb_t cb);

/**
 * @brief 天气凭据被上位机改写后的回调（用于立即触发一次天气拉取）。
 *
 * 为什么用回调而不是 hostlink 直接依赖 weather：
 *   weather 组件为了复用 json_lite 已经 REQUIRES hostlink，
 *   反向依赖会形成循环。main.c 启动时把 weather_request_refresh 注册进来。
 */
typedef void (*hostlink_weather_cb_t)(void);
void hostlink_set_weather_changed_cb(hostlink_weather_cb_t cb);

#ifdef __cplusplus
}
#endif
