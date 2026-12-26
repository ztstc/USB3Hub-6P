#pragma once
/**
 * @file bsp_pins.h
 * @brief 板级引脚定义 —— **支持两套板，靠 CONFIG_BSP_BOARD_OSPTEK 选择**
 *
 * 为什么要做板级切换而不是直接改引脚：
 *   自绘的 HUB 主板和采购的 OSPTEK 3.02" demo 板引脚**没有一项相同**，
 *   而且之后还会在自绘板上继续开发。直接改引脚等于把自绘板配置丢掉，
 *   来回切换全靠翻 git 历史 —— 那是产 bug 的温床。
 *
 * 用法：menuconfig → BSP → 目标板；或直接在 sdkconfig 里设
 *   CONFIG_BSP_BOARD_OSPTEK=y
 *
 * ⚠ 改任何引脚前，先确认改的是当前使用的那块板。
 */

#include "sdkconfig.h"

/* ============================================================
 * 板型选择
 * ============================================================ */
#define BSP_BOARD_HUB        0   /* 自绘 HUB 主板 */
#define BSP_BOARD_OSPTEK     1   /* OSPTEK 3.02" 170x560 demo 板 */

/* Kconfig 在配置为 n 时**根本不会定义**这个宏（不是定义成 0），
 * 所以只能用 #ifdef 判断，不能写 #if。
 * 曾经用 #if 判断一个未定义的宏 —— 那样在 -Wundef 下会报警，
 * 且有人手改成 =0 时语义就完全相反了。 */
#ifdef CONFIG_BSP_BOARD_OSPTEK
#define BSP_BOARD            BSP_BOARD_OSPTEK
#else
#define BSP_BOARD            BSP_BOARD_HUB
#endif

#if BSP_BOARD == BSP_BOARD_OSPTEK

/* ---------------- OSPTEK demo 板（AXS15231E 170x560） ----------------
 * 来源：display-tft-3.02inch-170x560-main/examples/
 *       esp32s3-3.02-tft-170x560-spi-axs15231e-bringup/main/board_config.h
 * 该板背光是 GPIO38 → MOS 栅极（高电平亮，可 LEDC PWM 调光）；触摸走独立 I2C（GPIO40/41）。 */
#define BSP_LCD_SCLK        (15)
#define BSP_LCD_D0          (13)    /* MOSI */
#define BSP_LCD_D1          (12)    /* 未用（QSPI 才需要） */
#define BSP_LCD_D2          (11)    /* 未用 */
#define BSP_LCD_D3          (10)    /* 未用 */
#define BSP_LCD_CS          (47)
#define BSP_LCD_RST         (16)
#define BSP_LCD_DC          (14)    /* SPI 模式的命令/数据选择脚 */
#define BSP_LCD_TE          (9)
#define BSP_LCD_BL          (38)

/* demo 板改用 **SPI 模式**，不用 QSPI。
 *
 * 为什么：AXS15231B 在 QSPI 下，驱动组件的 draw_bitmap **只发 CASET、不发 RASET**
 * （见 esp_lcd_axs15231b.c:326，QSPI 分支跳过行范围），并且非 y=0 的行用
 * RAMWRC(0x3C)"从上次位置继续"。结果是窗口设置被忽略，数据写到错误行，
 * 逐帧累积成从上往下蔓延的杂点。我试过自己补发 CASET+RASET+RAMWR，
 * 结果是整屏上移、只有顶部 1~5mm 可见 —— 说明该面板在 QSPI 下
 * **根本不支持随机定位行**，只能顺序写 GRAM。
 *
 * SPI 模式没有这个问题：DC 脚区分命令/数据，CASET/RASET 正常生效，
 * 每帧都能精确指定窗口。厂商的 LVGL9 示例就是 SPI(esp32s3-idf5-axs15231b-spi-lvgl9)，
 * 是验证过的组合。
 *
 * 代价：理论带宽从 4 线降到 1 线。但实测 40MHz SPI 下刷 560x170 全屏约 40ms，
 * partial 刷新（40 行）约 9ms，对 8ms 的刷新节拍够用。
 * 若日后需要更高帧率，可以再做 QSPI + 整屏双缓冲（只能顺序写完整屏）。 */

#define BSP_TOUCH_SDA       (40)
#define BSP_TOUCH_SCL       (41)
#define BSP_TOUCH_INT       (39)
#define BSP_TOUCH_RST       (42)

/* demo 板上**没有** INA3221 / CH637 —— 这两个外设只存在于自绘 HUB 板。
 * 给 -1 占位，相关驱动探不到器件会返回错误，bsp_board_init 只 WARN 不阻断；
 * UI 对应位置显示 "--"。这正是想要的：在 demo 板上只验证 GUI，
 * 不假装测到了电流。 */
#define BSP_SENS_SDA        (-1)
#define BSP_SENS_SCL        (-1)
#define BSP_SMB_CLK         (-1)
#define BSP_SMB_DAT         (-1)

#define BSP_BOARD_HAS_SENSORS   0
#define BSP_BOARD_HAS_HUB_IC    0

#else  /* ================= 自绘 HUB 主板 ================= */

/* 约束（ESP32-S3-WROOM-1-N16R8）：
 *  - GPIO19/20 固定给 USB D-/D+，接 CH637W 的 7# 下行口（USB-Serial-JTAG）
 *  - GPIO33~37 被 Octal PSRAM 占用，不可用
 *  - GPIO0 / 3 / 45 / 46 为 strapping，避免用于 I2C/中断
 *  - GPIO43/44 默认给 UART0 日志 */

#define BSP_LCD_SCLK        (12)
#define BSP_LCD_D0          (11)
#define BSP_LCD_D1          (13)
#define BSP_LCD_D2          (14)
/* 2026-12-12 网表 _1：D3/CS 对调，回到 FSPI IOMUX：
 *   D3 = GPIO9  (FSPIHD)
 *   CS = GPIO10 (FSPICS0)
 * QSPI 串阻 22Ω 在网表 R30~R35，PCB 放在 ESP32 端。 */
#define BSP_LCD_D3          (9)
#define BSP_LCD_CS          (10)
#define BSP_LCD_RST         (8)
#define BSP_LCD_TE          (7)     /* 撕裂同步，接到面板 TE 脚 */
#define BSP_LCD_BL          (6)     /* 背光 PWM */

/* 采样：INA3221 x2（I2C0）
 * V1.6：两片 INA3221 各 3 通道 → 6 通道对应 1#~6# 用户口。
 * V1.7：删除 AW9523B 后 I2C0 上只剩这两片，GPIO2 释放。
 *   #0 @0x40 → ch0~2（1#~3#）
 *   #1 @0x41 → ch3~5（4#~6#）
 * 地址由 A0 决定：0x40 = A0→GND，0x41 = A0→VDD。 */
#define BSP_SENS_SDA        (17)
#define BSP_SENS_SCL        (18)

/* 触摸：AXS15231E 内置触摸（I2C，与采样共 I2C0）
 * H-13 定案（方案 B）：I2C0 @400kHz → INA3221 #0/#1 + 触摸 0x3B（GPIO17/18）
 *                     I2C1 @100kHz → CH637W SMBus 0x16（GPIO39/38）
 * 板上只需要**一对** 4.7kΩ 上拉，不要再给触摸单独拉一组。 */
#define BSP_TOUCH_SDA       BSP_SENS_SDA
#define BSP_TOUCH_SCL       BSP_SENS_SCL
#define BSP_TOUCH_INT       (15)
#define BSP_TOUCH_RST       (16)

/* CH637W SMBus 从机（地址 0x16） */
#define BSP_SMB_CLK         (39)
#define BSP_SMB_DAT         (38)

#define BSP_BOARD_HAS_SENSORS   1
#define BSP_BOARD_HAS_HUB_IC    1

/* 2026-12-24 网表修正了 U23 pin1/2 后，六路电流采样全部为正向；
 * 旧板（当前在用的板）只有物理端口1/界面 A4 仍反接。下一版新板编译时
 * 定义 BSP_INA_PORT1_REVERSED=0（或把这里改成 0），取消最后的取反。 */
#ifndef BSP_INA_PORT1_REVERSED
#define BSP_INA_PORT1_REVERSED 1
#endif

#endif /* BSP_BOARD */

/* ---------------- 两板共通 ---------------- */
#define BSP_TOUCH_ADDR      (0x3B)

/* ---------------- 其它（仅自绘板有意义） ---------------- */
#define BSP_VBUS_UP_ADC     (1)     /* 上行 VBUS 分压，判断 PC 是否带电 */
#define BSP_CH637_RST       (21)    /* 可选：由 MCU 控制 CH637 复位（不用时短接 VDD33） */

/* I2C 从机地址（I2C0 = 传感器总线） */
#define BSP_ADDR_CH637      0x16
#define BSP_ADDR_INA3221_0  0x40    /* INA3221 #0：ch0~2 → 1#~3# */
#define BSP_ADDR_INA3221_1  0x41    /* INA3221 #1：ch3~5 → 4#~6# */

/* 兼容别名：旧代码若仍引用 INA226 地址，语义上就是 #0。 */
#define BSP_ADDR_INA226     BSP_ADDR_INA3221_0
