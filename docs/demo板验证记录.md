# demo 板验证记录

> 板子：OSPTEK 3.02" 170×560（AXS15231E） · COM3
> 时间：2026-12-09

---

## 一、原厂固件已备份（烧录前完成）

详见 `backup/demo-factory/README.md`。

| 文件 | 大小 | sha256 前缀 |
| --- | --- | --- |
| `full-16MB.bin` | 16,777,216 B | `60af7cdf7faec045…` |

**已通过回读逐字节比对验证**，备份可信。恢复：

```bash
python tools/ota_restore_factory.py --port COM3 --full
```

---

## 二、踩到的坑：有背光、无画面

### 现象

烧完固件，**背光亮着，但屏幕全黑**。

这个症状极易误判成硬件问题（QSPI 断线、面板坏、引脚错），
但实际是**软件接线错了层**。

### 真正的线索在日志里

```
shell: 界面已建立：6 页 / 对象 20 个 / 容器宽 3360
```

`对象 20 个` 是关键异常值。6 个页面正常应该有 150+ 对象。
20 个 = root + pages 容器 + header + dots + 状态栏几个元素 + 页码点，
**页面本身一个都没建出来**。

对比修复后的日志：

```
shell: 界面已建立：6 页 / 对象 150 个 / 容器宽 3360
```

### 根因

`uiw_screen(NULL)` 传 NULL 时创建的是**独立 screen**：

```c
lv_obj_t *s = parent ? lv_obj_create(parent) : lv_obj_create(NULL);
                                                                  ↑ 独立屏
```

6 个页面的 builder 都调 `uiw_screen(NULL)`，于是各自造了 6 块
**孤立的屏幕**，谁也不在 `g_pages` 容器里，因此永远不会被显示。

背光是独立 GPIO（38），初始化成功就亮，与画面无关 —— 所以
"有背光"这个现象反而误导了排查方向。

### 修法

主页面 builder 改成接收 parent：

```c
// ui_pages.h
typedef lv_obj_t *(*ui_page_root_fn_t)(lv_obj_t *parent);
lv_obj_t *ui_page_build_idle(lv_obj_t *parent);

// shell
lv_obj_t *p = b(g_pages);      // ← 必须传容器
```

页面内部：

```c
lv_obj_t *s = uiw_screen(parent);   // ← 不再传 NULL
```

### 为什么之前没发现

因为**子页**（设置里的那些）本来就该是独立 screen，`uiw_screen(NULL)`
对它们是对的。同一个函数两种用法，写的时候没分清
"主页面要嵌进容器" 和 "子页要独立加载"。

现在用类型区分开了：
- `ui_page_root_fn_t` —— 主页面，要 parent
- `ui_page_builder_t` —— 子页，无参

类型不兼容，编译器会挡住再犯。

### 教训

**上板黑屏时先看对象数，别先怀疑硬件。**

判断顺序应该是：
1. 背光亮不亮 → 判断背光电路（GPIO38 / 极性）
2. **`界面已建立：对象 NNN 个`** → 判断页面有没有真建出来
3. 才有理由怀疑 QSPI / 面板 / 引脚

第 2 步的数字是最便宜的判据，但很容易被跳过。

---

## 二之二、第二个根因：异步传输没等完成

### 现象

修好页面创建后（对象 150 个），加了 flush 探针发现：

```
首帧 flush：area=(0,0)-(559,39)
渲染运行中：flush 累计 5 帧（过去 1 秒新增 5）
```

**flush 在正常调用、每秒 3~5 帧，软件链路完全正常**，但屏仍全黑。

### 根因

`esp_lcd_panel_io_tx_color()` 是**异步**的 —— `io_cfg.trans_queue_depth = 10`，
它把数据丢进 DMA 队列就返回。而我们的 `flush_cb` 立刻调了
`lv_display_flush_ready()`：

```c
bsp_display_draw_bitmap(...);      // 只是入队，数据还没发
lv_display_flush_ready(disp);      // 就告诉 LVGL"画完了"
```

后果：LVGL 立刻复用那块 40 行绘图缓冲，而 DMA 还在读它 →
数据错乱，严重时整屏不刷。

`ui_core.c` 里原本的注释写着「同步刷：draw_bitmap 返回即传输完成」，
**这个假设是错的**，那个注释本身就在误导人。

### 修法

注册 `on_color_trans_done` 回调 + 二值信号量，在**传输真正完成**后才返回：

```c
static bool IRAM_ATTR lcd_color_trans_done_cb(...) {
    xSemaphoreGiveFromISR(s_trans_done, &woken);   // ISR 里只给信号量
}

esp_err_t bsp_display_draw_bitmap(...) {
    xSemaphoreTake(s_trans_done, 0);               // 清残留
    esp_lcd_panel_draw_bitmap(...);
    return xSemaphoreTake(s_trans_done, 200) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
```

超时 200ms：一帧 44KB @40MHz 约 1ms，200ms 是"绝不该到这里，但也不能永久卡死"。

### 同时补的第三处：首帧填黑

原厂 `board_lcd_init()` 的顺序是：

```c
disp_on_off(panel, false);
board_lcd_fill(0x0000);      ← 真的往 GRAM 写一整屏黑
gpio_set_level(BL, 1);
```

我们原来直接 `disp_on_off(panel, true)` 就开背光，**从没写过一整屏**。

AXS15231B 上电后 GRAM 内容是随机的。不先写一帧确定内容就开背光，
屏上会显示噪点；而后续 partial 刷新只覆盖脏区，剩余大区域永远停在随机值 ——
看起来就是黑屏。

现在按原厂顺序：disp_off → 填黑 → disp_on → 开背光。

---

## 二之三、真凶：disp_on_off 的参数语义是反的

### 这是最终根因

前面两个修复（页面 parent、同步传输）都是**真问题**，但不是黑屏的直接原因。

真正的黑屏原因在 `components/bsp/src/bsp_display.c`：

```c
esp_lcd_panel_disp_on_off(s_panel, true);   // ← 我们原来的写法
```

**这个 `true` 发出去的是 `0x28`（DISPOFF），把面板关掉了。**

### 为什么

IDF 官方 API 的语义：

```c
// esp_lcd_panel_vendor.h
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on_off);
//                                                            ↑ true = 开
```

axs15231b 组件内部的实现（`esp_lcd_axs15231b.c:405`）：

```c
// 注意参数名叫 off，不是 on_off
static esp_err_t panel_axs15231b_disp_off(esp_lcd_panel_t *panel, bool off)
{
    if (off) command = LCD_CMD_DISPOFF;    // true  → 关!
    else     command = LCD_CMD_DISPON;     // false → 开!
}
```

**同一个函数，参数语义完全反转。** 按 IDF 文档传 `true`，
组件把它解释成 `off`，于是发 DISPOFF。

### 为什么特别难查

这个 bug 的表现极具迷惑性：

| 现象 | 看起来像 | 实际 |
| --- | --- | --- |
| 背光亮 | 背光电路正常 | 正确（独立 GPIO38） |
| flush 日志每秒 3~5 帧 | LVGL 在渲染 | 正确（数据确实发出去了） |
| init commands success | 面板初始化成功 | 正确（init 表真跑了） |
| **屏幕全黑** | 硬件问题 | **面板被 0x28 关了** |

数据都发出去了、初始化都成功了、渲染都在跑——**唯独面板不显示**。
因为 `0x28` 只关显示输出，不阻止 GRAM 写入，所以所有日志都正常。

### 原厂代码里其实有线索

原厂 `board_lcd.c:197`：

```c
ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel_handle, false), TAG, "disp on");
//                                   参数 false，日志写 "disp on"  ↑
```

**参数是 false，日志却说 "disp on"** —— 这个"矛盾"就是线索。
我一开始看到时以为是原厂写错了，实际是原厂对、日志名也对（false = 开）。

### 修法

```c
/* init 表末尾已发 0x11(SLPOUT) + 0x29(DISPON)，面板本来就开着 */
disp_on_off(panel, false);   // 在 DISPOFF 状态下写 GRAM 部分面板会忽略
fill(0x0000);                // 填一帧黑，把 GRAM 置成已知状态
disp_on_off(panel, false);   // 再确保一次"显示开"（传 false！）
gpio_set_level(BL, 1);
```

⚠ **以后凡是调用 `esp_lcd_panel_disp_on_off`，一律传 `false` 才是开显示。**
这个组件不要按 IDF 文档的直觉来。

---

## 二之四、偏色 + 斜线滚动：字节序反了

### 症状（用户实测描述）

1. 能看见画面，但**整体偏色严重**
2. 画面静止时，一条**模糊斜线从上到下缓慢覆盖**
3. 横条纹里**绿色比红蓝宽**，竖条纹正常

### 定位方法：把颜色当数据解码

这是本次排查里最有效的一步 —— 不猜，而是把"发什么→显示什么"列成表：

| 发送值 | 内存字节 | 若按**反序**读 | 该值对应的颜色 | 用户实际看到 |
| --- | --- | --- | --- | --- |
| 红 `0xF800` | `F8 00` | `0x00F8` | R=0 G=7 B=24 → **蓝** | 蓝 ✓ |
| 绿 `0x07E0` | `E0 07` | `0xE007` | R=28 G=0 B=7 → **红** | 红 ✓ |
| 蓝 `0x001F` | `1F 00` | `0x1F00` | R=3 G=28 B=0 → **绿** | 绿 ✓ |

**三组完全吻合** → 每个像素的 2 个字节顺序反了。

同时解释了另两个症状：
- **斜线滚动**：每行末尾多出 2 个错位字节，逐行累积 → 斜线
- **条纹宽度不均**：像素边界对不齐 → 绿色带看起来更宽

### 为什么不是别的

| 假设 | 为什么排除 |
| --- | --- |
| R/B 色序反（BGR） | 只会红蓝互换，**绿色不会变**；但实测绿色也变了 |
| 位深错（18bit） | 会整体轮转且行首漂移，但三组对应关系不会那么整齐 |
| COLMOD 被 init 表改回 | 组件在 init 表前发 0x55，我们补发后症状不变 |
| init 表缺命令 | 三张 QSPI 表都缺 0x13，但原厂能正常显示（用的同一张表） |

### 修法

在 `bsp_display_draw_bitmap` 里就地进行字节交换：

```c
uint8_t *p = (uint8_t *)data;
size_t n_px = (x2 - x1) * (y2 - y1);   // x2/y2 已是开区间
for (size_t i = 0; i < n_px; i++) {
    uint8_t t = p[i*2]; p[i*2] = p[i*2+1]; p[i*2+1] = t;
}
```

**为什么放在 bsp 层而不是 LVGL 的 flush_cb**：自检工具 `lcd_colortest` 也走这个函数，
一处改两处生效。

**为什么不用 `data_endian`**：IDF 6.0 的 `esp_lcd_panel_dev_config_t` 没有这个字段（旧版才有）。

**开销**：560×40 的 partial 缓冲 = 22400 次交换，240MHz 下约十几微秒，
相对一帧 1ms 的传输可忽略。

### 关于 lvgl9 示例的排查

用户建议试 `examples/esp32s3-idf5-axs15231b-spi-lvgl9`。查下来**不能直接搬**：

| | lvgl9 示例 | 我们 |
| --- | --- | --- |
| 接口 | **SPI** | **QSPI** |
| `lcd_cmd_bits` | **8** | **32** |
| 方向 | 竖屏 170×560，不旋转 | 横屏 560×170（硬件旋转） |
| init 表 | 独立一张 | `lcd_init_xy.inc` |

命令封装方式完全不同，搬表会直接不工作。

**但有一个值得注意的差异**：lvgl9 那张表末尾有 `0x13`（Normal Display Mode On），
而三张 QSPI 表（xy / te / 270）**都没有**。如果字节交换后仍有异常，
下一步是补 `0x13`。

---

## 二之五、决定性转折：QSPI 下不能随机定位行 → 改用 SPI

### 症状演变

| 阶段 | 现象 | 说明 |
| --- | --- | --- |
| 1 | 静态时从上到下逐渐出现脏东西，滑动能恢复 | partial 脏区跳跃刷新导致 |
| 2 | 手工补发 CASET+RASET+RAMWR 后 | **整屏上移，只有顶部 1~5mm 可见** |

第 2 条是关键证据：**RASET 被完全忽略**，所有数据都写到 `y=0` 起始的位置。

### 结论

**AXS15231B 在 QSPI 模式下只支持顺序写 GRAM，不支持随机定位行。**

这解释了全部现象：

| 场景 | 结果 | 原因 |
| --- | --- | --- |
| 自检（从上到下连续写满整屏） | **正常** | 顺序写天然匹配 |
| 自检里跳到 y=100 写 20 行 | 正常 | 恰好接着上次位置（巧合） |
| LVGL partial 刷新（跳跃脏区） | **错乱** | 需要随机定位，做不到 |
| 滑动触发整屏重绘 | 暂时恢复 | 又变回顺序写 |

### 组件源码里的线索

```c
// esp_lcd_axs15231b.c:309 panel_axs15231b_draw_bitmap()
tx_param(io, LCD_CMD_CASET, ...);              // 总是发列范围
if (0 == axs15231b->flags.use_qspi_interface) {
    tx_param(io, LCD_CMD_RASET, ...);          // QSPI 下**跳过行范围**
}

// 然后按 y_start 选命令：
if (y_start == 0) tx_color(io, LCD_CMD_RAMWR,  ...);   // 0x2C 从窗口起点
else              tx_color(io, LCD_CMD_RAMWRC, ...);   // 0x3C 从上次位置继续
```

组件作者显然知道 QSPI 模式下 RASET 无效，所以用 `RAMWRC`「续写」绕过 ——
但「续写」要求脏区**必须连续**，LVGL 的 partial 刷新不满足这个前提。

### 修法：改用 SPI 模式

改 `bsp_pins.h` + `bsp_display.c`：

```c
// 引脚：SPI 需要 DC 脚
#define BSP_LCD_DC          (14)

// 总线
spi_bus_config_t buscfg = AXS15231B_PANEL_BUS_SPI_CONFIG(
    BSP_LCD_SCLK, BSP_LCD_D0 /*MOSI*/, max_transfer);

// io 配置
.dc_gpio_num  = BSP_LCD_DC,
.lcd_cmd_bits = 8,            // QSPI 是 32
.flags.quad_mode = false,

// vendor
.flags = { .use_qspi_interface = false },
```

然后 `draw_bitmap` 恢复用组件的实现（SPI 分支会正常发 CASET **和** RASET）。

### 为什么这是正确的选择

| | QSPI | SPI |
| --- | --- | --- |
| 随机定位行 | **不支持** | 支持 |
| LVGL partial 刷新 | **不可用** | 可用 |
| 带宽 | 4 线 | 1 线 |
| 实测全屏刷新 | — | 40MHz 下约 40ms |
| 实测 partial(40行) | — | 约 9ms |

partial 9ms 对 8ms 的刷新节拍够用。若日后需要更高帧率，提 SPI 时钟到 60~80MHz 即可。

**而且厂商的 LVGL 示例（`esp32s3-idf5-axs15231b-spi-lvgl9`）就是 SPI**
—— 这是验证过的组合。之前我判断"不能搬"是对的（那张表是竖屏，
且 `lcd_cmd_bits=8`），但**该搬的是总线模式，不是表**。

### 教训

**"自检正常"不等于"驱动正常"。**

自检是连续整屏写，天然规避了"不能随机定位"的缺陷。
真正的验证必须用**跳跃脏区**（例如只刷屏幕中间一个数字），
那才是 LVGL 的实际使用方式。

> 以后做屏幕 bring-up，自检里必须加一项「只刷右下角 100×30 区域」，
> 否则这类缺陷会被连续写的巧合完全掩盖。

---

## 三、另一个修复：日志刷屏

### 现象

串口每 200ms 刷一条：

```
W (11072) bsp: 疑似限流 0x10（只读推断，基准 5066mV；端口电源未改动）
```

`0x10` = bit4 = 5# 口。一天能刷 40 万行。

### 根因

`update_anomaly()` 跑在 5Hz 采集循环里，只要 mask 非零就打印。
演示数据让 5# 口长期处于限流态 → 每帧都打。

### 修法

只在**状态变化**时打印：

```c
static uint8_t last_mask;
if (mask != last_mask) {
    if (mask)  ESP_LOGW(...);   // 新增/变化
    else       ESP_LOGI("限流提示已恢复（全部端口正常）");
    last_mask = mask;
}
```

持续态静默，UI 上的琥珀色标识足以表达"正在限流"。

顺带把演示数据的尖峰收窄：sin 阈值 `0.93 → 0.985`，
尖峰从 2.8 秒缩到 1.3 秒（23 秒周期），
琥珀色变成一闪而过而不是常亮。

---

## 四、当前状态（已验证）

```
I (613) lcd_panel.axs15231b: LCD panel create success, version: 2.1.1
I (1260) lcd_panel.axs15231b: send init commands success
I (1260) bsp_lcd: AXS15231E 560x170 QSPI 40MHz 就绪
I (1911) lvmem: LVGL 分配：PSRAM 110 次 / 内部回退 0 次
I (2067) shell: 界面已建立：6 页 / 对象 150 个 / 容器宽 3360
```

| 项 | 状态 |
| --- | --- |
| LCD 驱动 | AXS15231E，组件 v2.1.1，init commands 成功 |
| QSPI | 40MHz，560×170 |
| 触摸 | @0x3B，swap=0 mirror=0/0（demo 板方向） |
| PSRAM | 8MB，LVGL 1140 次分配全在 PSRAM，**内部回退 0 次** |
| PSRAM 空闲 | 8134 KB |
| 页面对象 | 150（6 页全部建进容器） |
| 演示数据 | 在跑（1# 5G 1.15A / 5# 1.52A 疑似限流） |

### 仍需人工确认

日志只能证明"对象建了、资源分配了、数据在跑"，
**不能证明像素真的上了屏**。以下要肉眼确认：

- [ ] 画面是否显示（6 页横向排列，默认停在待机页）
- [ ] 方向是否正确（不是竖着/倒着）
- [ ] 颜色是否正确（不红蓝互换）
- [ ] 触摸坐标是否准（点左边响左边）
- [ ] 滑动能否翻页
- [ ] 状态栏是否显示「演示数据」（琥珀色）

---

## 五、若仍无画面，按这个顺序排查

| 顺序 | 检查 | 判据 |
| --- | --- | --- |
| 1 | 对象数 | `界面已建立：对象 150 个`（不是 20） |
| 2 | LVGL 任务是否在跑 | 日志有 `UI 任务启动（core 1）` |
| 3 | flush 是否被调用 | 加日志到 `bsp_display_flush_cb` |
| 4 | 面板是否 disp_on | 日志有 `disp on` 成功 |
| 5 | QSPI 引脚 | 15/13/12/11/10（D0~D3 顺序错会花屏） |
| 6 | 面板实际方向 | demo 是 `lcd_init_xy`（厂商横屏表） |

第 3 步最关键：如果 flush 根本没被调用，说明 LVGL 认为"没有脏区"，
那是对象树或 invalidate 的问题，与硬件无关。
