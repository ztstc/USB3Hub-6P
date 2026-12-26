#pragma once
/**
 * @file bsp_hub.h
 * @brief CH637X 状态读取（SMBus 从机 0x16，块读 ≤32 字节）
 *
 * 寄存器（CH637 手册 5.7 / 5.10）：
 *   0xE4 PortUp_Status   bit6:U3连接 bit5-4:U3速率 bit2:U2连接 bit1-0:U2速率
 *   0xE5 Port12_Status   1#、2#（bit6/5-4 与 bit2/1-0）
 *   0xE6 Port34_Status   3#、4#
 *   0xE7 Port56_Status   5#、6#
 *   0xE8 Port7_Status    7#，且 bit3-1 = 110 开启"实时速率"功能
 *   0xEB..0xEE           各口实时上下行字节速率（每 4 字节一组）
 *
 * ⚠ 0xEB~0xEE 的字节序与"下传/上传"顺序手册未明确，本驱动把这两点做成
 *   可配置项（s_parse_cfg），首次上板必须用逻辑分析仪 + 已知流量核对（VP-03）。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define HUB_PORT_NUM   7

typedef enum {
    HUB_SPD_NONE = 0,
    HUB_SPD_LS,     /* 1.5 Mbps   */
    HUB_SPD_FS,     /* 12 Mbps    */
    HUB_SPD_HS,     /* 480 Mbps   */
    HUB_SPD_SS,     /* 5 Gbps     */
} hub_speed_t;

typedef struct {
    bool        connected;
    hub_speed_t speed;
    uint32_t    rx_bps;     /* 实时下传字节/秒 */
    uint32_t    tx_bps;     /* 实时上传字节/秒 */
} hub_port_t;

typedef struct {
    bool       upstream_u3;
    bool       upstream_u2;
    hub_speed_t upstream_speed;
    hub_port_t port[HUB_PORT_NUM];   /* index 0 → 1# 口 */
    bool       rates_ok;             /* 最近一次 0xEB~0xEE 扫描是否全部成功 */
    uint32_t   seq;
} hub_status_t;

/* 解析配置：首次实测后固定下来 */
typedef struct {
    bool big_endian;        /* 速率寄存器字节序 */
    bool rx_first;          /* 每组第 1 个 4 字节是否为"下传" */
} hub_parse_cfg_t;

esp_err_t bsp_hub_init(void);

/** 重新初始化/启用 CH637 SMBus（用于辅助供电先上电、host 后接入后的恢复） */
esp_err_t bsp_hub_recover(void);
esp_err_t bsp_hub_hard_recover(void);
/** 重启前停止并排空 SMBus 事务，避免在读写中途复位 CH637。 */
void bsp_hub_quiesce(void);
int bsp_hub_read_cfg(uint8_t reg, uint8_t *buf, int cap);
int bsp_hub_write_cfg(uint8_t reg, const uint8_t *buf, int n);

/** 读一次全部状态（约 2 次块读）。out 可为 NULL 仅刷新内部缓存。 */
esp_err_t bsp_hub_poll(hub_status_t *out);

/** 单独刷新实时速率（需先 enable_speed_monitor），2Hz 调用即可 */
esp_err_t bsp_hub_poll_rates(void);

/** 取最近一次快照（不访问总线，可在 UI 任务里调用） */
const hub_status_t *bsp_hub_snapshot(void);

/** 开启/关闭实时速率统计（会读改写 0xE8，只在初始化时调用一次） */
esp_err_t bsp_hub_enable_speed_monitor(bool en);

/** 调整解析配置（实测校准用） */
void bsp_hub_set_parse_cfg(const hub_parse_cfg_t *cfg);

/** 速率枚举转字符串，UI 直接用 */
const char *bsp_hub_speed_str(hub_speed_t s);

/**
 * 每口实时吞吐（`rx_bps`/`tx_bps`，单位**字节/秒**，寄存器直接给的就是速率
 * 而非累计计数，不需要自己差分）转成人看的串。写法：
 *   ≥1 MiB/s → `384.2 MB/s`；≥1 KiB/s → `512 KB/s`；其余 → `40 B/s`。
 * buf 建议 ≥16 字节。返回 buf 便于 printf 里直接用。
 */
const char *bsp_hub_rate_str(uint32_t bytes_per_s, char *buf, size_t n);
