# LVGL 接入骨架（components/ui）

日期：2026-12-06　状态：**已编译通过，中文点阵 + 端口总览页已接入，待上板验证**

## 这一步做了什么

真机此前**完全没有 UI**：`app_main()` 只初始化各组件然后 `printf`。本次建立最小接入层，把 LVGL 真正跑起来，并留一个自检页验证链路。

```
firmware/hub/components/ui/
├── CMakeLists.txt
├── idf_component.yml      依赖 lvgl/lvgl ~9.2.2
├── include/
│   ├── ui_core.h          ui_start() / ui_post() / UI_H_RES·UI_V_RES
│   ├── ui_indev.h         触摸注册
│   └── lv_conf.h          ⚠ 不生效的说明占位（见下文"坑 ①"）
├── include/ui_fonts.h     中文点阵声明
├── fonts/                 14 套中文点阵（从 sim/fonts 原样复制）
└── src/
    ├── ui_core.c          LVGL 初始化 + flush + tick + 主循环
    ├── ui_indev.c         bsp_touch_read → lv_indev
    ├── ui_pages.c         页面入口（默认进端口总览；可切自检页）
    └── ui_page_ports.c    P1 端口总览，读 bsp_board_state()
```

### 职责边界

- `ui_core` **只负责把 LVGL 跑起来**，不画任何界面。这样 `sim/main.c` 的页面代码将来能原样搬过来。
- 页面由 `ui_pages_init()` 这一个弱符号入口提供，`ui_core` 通过 `extern ... __attribute__((weak))` 调用。没定义时不崩，只打一条 warn。

### 关键实现细节

| 项 | 做法 | 理由 |
| --- | --- | --- |
| 绘图缓冲 | 单缓冲 partial 模式，560×**40 行**（44.8 KB） | 约整屏 24%；带太短则 flush 次数多，带太长吃 RAM。必须 `MALLOC_CAP_DMA \| MALLOC_CAP_INTERNAL` |
| flush | **同步**：`draw_bitmap` 返回即完成，直接 `flush_ready()` | 单缓冲做异步必须再配信号量，否则下一帧覆盖上一帧 |
| 坐标 | `area->x2 + 1` / `area->y2 + 1` | LVGL 是**闭区间**，esp_lcd 要**开区间**。少加 1 会留残影 |
| tick | `lv_tick_set_cb()` 直接读 `esp_timer_get_time()` | 省一个 1 kHz 定时器 |
| 任务 | 绑 **core 1**，栈 8 KB，优先级 4 | core 0 上是 WiFi + 采集；4 KB 栈在复杂页面会溢出 |
| 跨任务 | `ui_post()` 投递函数指针，**0 超时不阻塞** | LVGL 非线程安全；投递方绝不能被 UI 拖慢 |

## 上板前必须知道的 6 个坑

### ① `lv_conf.h` 不生效 —— 别在这里改配置

LVGL 的 ESP-IDF 托管组件默认 `CONFIG_LV_CONF_SKIP=y`，也就是**忽略用户 `lv_conf.h`，改用它自己的 Kconfig**。

我第一次写了一整份 `lv_conf.h`（内存后端、断言、控件开关全都配了），**完全没生效**，白费一轮调试。

正确做法：改 `sdkconfig` 里的 `CONFIG_LV_*`，改完 `idf.py reconfigure` 再 build。

当前实际生效的关键值：

```
CONFIG_LV_COLOR_DEPTH_16=y          RGB565，匹配 AXS15231E
CONFIG_LV_MEM_SIZE_KILOBYTES=64     LVGL 对象/样式开销（不含绘图缓冲）
CONFIG_LV_USE_FLEX=y                sim 页面用了 flex
CONFIG_LV_USE_CHART=y               波形页
CONFIG_LV_USE_ARC=y                 远程开机长按环
CONFIG_LV_FONT_MONTSERRAT_14=y      自检页临时用
CONFIG_LV_USE_LOG=y                 本次已开（WARN 级）
```

### ② 触摸驱动**没有**独立组件

`espressif/esp_lcd_axs15231b` 这一个托管组件**同时含显示和触摸驱动**：

- 显示：`esp_lcd_new_panel_axs15231b()` → `include/esp_lcd_axs15231b.h`
- 触摸：`esp_lcd_touch_new_i2c_axs15231b()` → **也在这个头文件里**

**不存在 `esp_lcd_touch_axs15231b.h`**。`bsp_touch.c` 原本写了 `#if !__has_include("esp_lcd_touch_axs15231b.h")` 的守卫 + 两处 include，导致恒假、编译期直接 `#error`。已修正为 include `esp_lcd_axs15231b.h` + `esp_lcd_touch.h`。

### ③ ESP-IDF 6.0 的 `driver` 组件不转发头文件

`driver` 是聚合组件，`#include "driver/ledc.h"` 这类路径必须显式依赖对应子组件：

```cmake
REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_driver_i2c
```

否则报 `fatal error: driver/ledc.h: No such file or directory`（这是我们实测踩到的）。

### ④ `bsp_display_ready()` 之前不存在

UI 层需要知道"屏幕到底起没起来"才能决定要不要创建 LVGL display。原来 `bsp_display.c` 只有 `config` 宏判断，没有运行时查询。已补：

```c
bool bsp_display_ready(void) { return s_panel != NULL; }   /* 启用显示时 */
bool bsp_display_ready(void) { return false; }             /* 未启用时 */
```

`ui_start()` 据此返回 `ESP_ERR_NOT_SUPPORTED`，`main.c` 只打 warn 不崩机 —— 这样**同一份固件在无屏板子上也能跑**。

### ⑤ `BSP_ENABLE_DISPLAY` / `BSP_ENABLE_TOUCH` 原本都是 `n`

这两个开关此前一直关着，`bsp_display_init()` / `bsp_touch_init()` 整个被编译掉——**这就是"真机屏幕从来没亮过"的直接原因**。本次已改为 `=y`。

### ⑥ 文件末尾的 `` 会炸 CMake

写入工具曾把 `` 残留在 `CMakeLists.txt` 末尾，CMake 报：

```
Parse error. Expected a command name, got unquoted argument with text
```

排查花了一轮。**写完文件要 `tail` 看一眼**。

## 自检页

上板后屏幕应显示：

```
UI 自检 · 接入成功
屏幕 560 x 170   LVGL 9.2.x
固件 <版本>
tick 12 s   frames 743            ← 数字在变 = 主循环活着
touch: 已就绪（点任意处看坐标）     ← 点屏幕变成 x=... y=...
```

**怎么用它定位问题**：

| 现象 | 说明问题在 |
| --- | --- |
| 全黑 | QSPI/panel/背光没起来 → 看 `bsp_display_init()` 日志 |
| 有字但 tick/frames 不变 | LVGL 主循环没跑 → 看 `ui_loop_task` 是否创建成功 |
| tick 在变但文字错位/花屏 | flush 坐标或缓冲问题 → 查 `x2+1` |
| 点了没反应 | indev 没注册 → 看 `bsp_touch_ready()` |
| 画面上下/左右颠倒 | `bsp_touch.c` 的 `TOUCH_SWAP_XY / MIRROR_X / MIRROR_Y` |

## 体积与资源

| 项 | 数值 |
| --- | --- |
| `usbhub.bin` | **1,415,488 B**（`0x159940`），4 MB 分区剩 **66%** |
| LVGL + 显示/触摸驱动 | 约 290 KB（接入前 1,043,916 B） |
| 14 套中文点阵 | 约 355 KB（`text` 段实测） |
| 绘图缓冲 | 44.8 KB 内部 RAM |
| LVGL 自身内存池 | 64 KB |
| UI 任务栈 | 8 KB（core 1） |

## 下一步

1. **上板验证**（这一步没做，目前只能算"编译通过 + 模块已链接"）
2. 端口页上板核对：速率档位是否正确、`--` 是否在传感器失联时出现
3. 波形页（含单轴速率曲线、动态量程）
4. 待机页时间（读 `timesync`）
5. 页面导航（左右滑动切 6 页 + 状态栏常驻）
6. 性能页 / WOL / 更新页接线
7. 天气组件（`components/weather`）与 IP 定位

## 遗留

- 自检页用的是 LVGL 内置 `montserrat_14`，**不含中文**。真正的中文界面必须先把 sim 的点阵字库搬过来，否则中文全是豆腐块。
- 触摸方向只按厂商示例配了 `swap_xy + mirror_x`，**必须上板实测**四个组合。
- LVGL 日志目前 WARN 级，够了；若上板出现异常再临时提到 INFO。
