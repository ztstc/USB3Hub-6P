#pragma once
/**
 * @file ui_state.h
 * @brief 界面层的跨页状态（替代模拟器的 g_xxx 全局变量）
 *
 * 为什么集中管理：
 *   · 模拟器把这些全放在 main.c 的全局变量里，因为只有一个 .c
 *   · 固件每页一个文件，全局散落各处会导致"谁改了它"无法追踪
 *   · 集中后可以在一个地方看清所有可持久/半持久状态，也便于加锁
 *
 * 重要：这里只放**界面偏好**，不放硬件测量值。
 * 测量值永远从 bsp_board_state() 现读，不缓存 —— 缓存会产生
 * "屏上数字与真实值不一致"这类最难查的问题。
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int  sel_port;      /* 波形页选中的端口 0..5 */
    int  wave_mode;     /* 0 = 电压电流 / 1 = 上传下载 */
    int  lang;          /* 0 简体中文 / 1 English（当前只有中文可用） */
    int  bright;        /* 亮度档 0..7（8 档）；4 = 62.5% */
    int  off_idx;       /* 自动息屏 0=5分 1=10分 2=30分 3=永不 */
    int  ip_auto;       /* 0 手动选城市 / 1 按 IP 自动定位 */
    int  wake_state;    /* 0 待机 / 1 按压中 / 2 已开机 */
    int  prov_on;       /* 配网页是否开着（离开要关热点） */
    int  forget_arm;    /* WiFi 忘记的二次确认已武装 */
    int  reset_done_port; /* 刚重置完电量的端口，-1 无 */
    uint32_t page_mask;   /* 主页面显示位图：bit0 idle ... bit6 deepseek */
    int      default_page; /* 开机默认显示的页面（必须是可见页） */
    uint8_t  page_order[11]; /* 主页面排列顺序：page_order[0] 是第一个可见页 */
    uint32_t page_order_rev; /* 排序修改版本（内存态，用于 shell 重排检测） */
    int  idle_style;       /* 0=经典 1=数码管 2=自定义背景壁纸 */
    int  wall_theme;       /* 0=浅色主题(深色衬底白字) 1=深色主题(浅色衬底深字) */
    int  startup_page;     /* 电脑开机后自动切到的页面；-1=关闭 */
    int  startup_delay;    /* 电脑开机后延时秒数 0..300 */
    int  shutdown_page;    /* 电脑关机后自动切到的页面；-1=关闭 */
    int  shutdown_delay;   /* 电脑关机后延时秒数 0..300 */
    int  telemetry_ms;     /* 上位机实时状态上报周期ms：200..2000（5Hz..0.5Hz） */
    bool remote_shutdown; /* 允许 WOL 页在电脑在线时保留并发送关机指令 */
} ui_state_t;

/* 页面位图：与 ui_page_t 一一对应 */
#define UI_PAGE_BIT(p) (1u << (p))
#define UI_PAGE_MASK_ALL 0x7FFu

ui_state_t *ui_state(void);

/** 亮度档 → 百分比（四舍五入）。5/8 要显示 63% 而不是 62%。 */
int ui_state_bright_pct(void);

/* ---------------- 城市表 ---------------- */
/* 与模拟器同一份静态数据。V1.9 未接真实定位服务时，
 * 城市选择只能在这张表里选；表外的城市由手动输入补（后续）。 */
#define UI_REGION_N        11   /* 直辖市 + 10 省，与 sim/main.c 的 REGION_N 一致 */
#define UI_MAX_CITY_OF_REGION 12

const char *const *ui_state_cities_of(int region);   /* 返回该省的城市数组（12 项） */
const char *ui_state_region_name(int region);
int         ui_state_region_count(void);

/** 手动选择的城市（城市页/持久化用） */
const char *ui_state_city(void);

/**
 * @brief 界面显示用的城市：自动定位开启且已定位时返回定位城市，
 *        否则返回手动城市。只影响显示，不修改手动选择。
 */
const char *ui_state_display_city(void);

/** 天气数据实际来源城市（wd.shi）；无数据时退回 display city。 */
const char *ui_state_weather_city(void);
void        ui_state_set_city(const char *city);

/** 启动时从 NVS 读取界面偏好（失败用默认值，不阻断启动） */
void ui_state_load(void);

/** 保存（只存真正需要跨重启的：城市、亮度、息屏、语言） */
void ui_state_save(void);
