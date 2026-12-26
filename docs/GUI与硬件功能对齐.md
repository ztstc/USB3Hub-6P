# GUI ↔ 硬件功能对齐审计（V0.17）

> 触发原因：用户要求「核对 gui 功能是否和硬件功能对齐」，并同时指出 4 个越权/缺失问题。
> 审计日期：2026-12-01。本文是**能力对账表**，不是设计稿；版式以 `docs/UI规格说明.md` 为准。
> **V0.14 更新**：用户确认「上位机通过 USB CDC 连接 ESP32，也可设置 SSID / 密码 / MAC，同时播报性能信息，开机启动」。M6 因此从「零代码」变为 `components/hostlink` + `host/usbhub_agent.py` 已落地并通过编译，传输层由规划书原定的 TCP 23333 改为 USB CDC。本文 §1/§3.1/§4/§5/§6.2/§6.4/§7/§8 已同步。
> **V0.15 更新（采样驱动落地）**：`components/bsp/src/bsp_monitor.c` 已从 `TCA9548A + INA226×8` 重写为 **INA3221×2（6 通道）** 驱动，本文 §0.1 基准、§4 映射表相应同步。新增一条 UI 硬约束：**某片 INA3221 失联时，它对应的 3 个通道 `valid=false`，UI 必须显示 `--`，不能显示 `0.00A`**（把「没数据」显示成「0 安培」是撒谎）。驱动详见 `docs/BOM与成本核算.md` §5.2。
> **V0.17 更新（文案边界，2026-12-02）**：用户指出五处「不该给用户看的提示」——`200ms 线性过渡`、`CH637 组级管理 · 本机只读`、`限流 1.5A 硬件固定`、`CH217A 自主限流 / 并过温关断`、`整页重建（lv_obj_clean + 重建）`。这些是**实现说明**，已全部从 HTML 与 LVGL 移除：端口页页脚改合计功率、异常页改「建议」三步、语言页删 QA 备注、亮度页删动画参数、关于页芯片型号改接口规格。新增硬规则见 `docs/UI规格说明.md` §2.0。
> **V0.16 更新（V1.7 只读架构）**：用户拍板 **ESP32 不再控制任何端口电源、删除 AW9523B**。6 路 `EN#` 改由 CH637W `PWREN1#/2#` 组级直驱，`FLAG#` 只汇入 `OVCUR1#/2#` 上报主机；L3 软件断电 / 跳闸阈值 / 重试 / 延迟上电整条作废。`bsp_state_t` 的 `fault_mask` 改为 `anomaly_mask`（`current_anomaly.h` 的「疑似限流」只读推断位），`state.fault` → `state.anom`。**`portpower` 改「端口状态」只读页、`fault` 改「异常提示」只读告警页，删除端口开关、恢复供电、忽略、自动重试、跳闸阈值滑块等一切执行器**。本文 §0.1/§1/§3.1/§3.2/§4/§5/§6.7/§7/§8 已同步。

---

## 0. 审计口径

### 0.1 基准文件

| 类别 | 文件 | 作用 |
| --- | --- | --- |
| 需求源 | `docs/USB3-Hub-项目规划.md` **V1.7** | FR-01~FR-10、模块 M0~M6、NDJSON 协议、数据模型；§7.3 传输层改 USB CDC；**V1.7 架构变更块为当前基准** |
| 上位机契约 | `docs/上位机协议规范.md` V1.0 | `hello` / `metrics` / `cfg` / `cmd` / `ack` / `state` 帧定义与容错规则 |
| UI 规格 | `docs/UI规格说明.md` | 页面清单、字号、对比度、配网/电量/亮度行为定义 |
| HTML 原型 | `docs/ui-prototype.html` V12 | 交互与文案基准，深链 `#pN` / `#sub=xxx` / `#wifiv=xxx` |
| LVGL 实现 | `sim/main.c` | 27 帧无头渲染，是 GUI 的**实际代码** |
| 真机固件 | `firmware/hub/` | BSP（**V1.7 只读观测**：INA3221×2 / 6 通道、无 AW9523B、无端口电源控制、`current_anomaly.h` 只读推断）+ `netwifi` + `wol` + `ota` + **`hostlink`** + `main/main.c` |
| PC 上位机 | `host/usbhub_agent.py` | USB CDC 探测、1Hz 遥测、SSID/密码/MAC 下发、指令执行、开机自启 |

### 0.2 四类标签

| 标签 | 含义 | 判定条件 |
| --- | --- | --- |
| `A 已对齐` | UI 有，固件有可直接调用的 API | 真机只需数据绑定与事件接线 |
| `B 演示数据` | UI 有，规划里有，但**当前固件无实现** | 原型阶段的假数据；真机接入前不得暴露成可用功能入口 |
| `C 硬件有 UI 缺` | BSP/固件有能力，但 GUI 缺流程、缺入口或缺语义 | 需要补 UI 或补交互说明 |
| `D 语义不符` | UI 文案/交互暗示了硬件或固件做不到的能力 | 必须改文案、改交互或补实现，不能留着 |

### 0.3 一条硬规则

> **GUI 不得出现固件未落地的能力入口。**

这条来自本次用户反馈：性能页曾被擅自加上「睡眠 / 重启 / 关机」。规划书 §2.1 的 FR-10 确实写了「屏幕下发关机指令」，但那是 **M6 上位机指令通道**的规划能力，V0.12 审计时固件连 TCP 服务端都没有，把规划能力当成已实现能力画成按钮就是越权。规划能力可以画在 HTML 原型里做**版式验证**，但必须在审计表里标 `B`，并在真机 UI 抽取时剔除或置灰。

**V0.14 补充**：`components/hostlink` 已实现 `cmd` / `ack` 帧的接收与执行（`hostlink_send_cmd()` 下发、上位机 `on_cmd()` 执行并回 ACK），FR-10 的**通道**不再缺失。但「屏幕上下发关机」仍需一个 UI 入口，而规格 V0.12 已明确性能页不放远程操作，入口放哪里未定稿。因此**通道 ≠ 入口**，硬规则依旧生效：没有确定入口的 GUI 仍不得画按钮。

---

## 1. 结论速览

**当前真机固件不是产品固件，是 BSP 冒烟测试。** `firmware/hub/main/main.c` 的 `app_main()` 依次做：`bsp_board_init()` → `bsp_board_start()` → `netwifi_init()` → `wol_init()` → `ota_init()` → **`hostlink_init()`**，然后每 2 秒 `printf` 打印端口表、WOL 目标 MAC 与上位机在线状态 / CPU / GPU / RAM 摘要。**没有 `components/ui/`，没有任何 LVGL 真机代码；SNTP、天气未实现。WOL 已有 `components/wol`（魔术包 + NVS 目标 MAC + ICMP 探测）并在配网页落地配置入口；M6 已有 `components/hostlink`（USB CDC / NDJSON / 心跳 / 配置下发 / 指令通道）并通过编译，但两者都还没被真机 UI 消费。**

因此 GUI 与硬件的对齐状态是：

| 维度 | 结论 |
| --- | --- |
| 底层数据链路（端口状态、V/I/P、只读异常提示、亮度） | `A 已对齐`，BSP 接口齐全，可直接绑定 `bsp_board_state()` 快照；**V1.7**：快照已无 `fault_mask`，改读 `anomaly_mask`（只读推断位），端口电源不可控 |
| 联网与升级（WiFi 扫描/配网/状态、OTA 四态） | `A 已对齐`，`netwifi` 与 `ota` 组件 API 齐全 |
| 主机相关（性能 4 指标、远程开机、关机指令、在线判定） | **V0.14：`C` 为主**——数据源与指令通道已落地（`hostlink_state()` / `hostlink_is_online()` / `hostlink_send_cmd()`），但真机 UI 未接线，模拟器仍是假数据；WOL 长按动作与 FR-10 的 UI 入口仍未定 |
| 时间与天气（待机时钟、天气卡、城市表） | `B`，无 SNTP、无天气源，本地时间亦未持久化 |
| 持久化语义（累计电量、语言、配网凭据） | 凭据已落 NVS（`A`）；电量、语言为 `D`（规格要求持久化，BSP 只在 RAM 累计） |
| 上位机 ↔ 设备通道（V0.14 新增） | `A`（固件侧协议栈 + PC 端 Agent 均编译/运行验证通过）/ `C`（真机未实测 USB CDC 收发包、GUI 未消费） |

一句话：**"看得见的硬件"全部对齐；"看得见的电脑"的底层通道已经打通，但屏幕上的线还没接**。V0.12 的越权风险已消除，剩下的主要是 M4 真机 UI 抽取与接线工作量。

---

## 2. 用户提出的 4 项修正 → 对齐结论

| # | 用户问题 | 根因 | 本次修正 | 对齐标签 | 证据 |
| --- | --- | --- | --- | --- | --- |
| 1 | 性能页面怎么擅自加上了电脑开关机功能 | 把规划书 FR-10（M6 指令通道）当成已实现能力 | `build_perf()` 删除「远程操作 睡眠/重启/关机」整段，页面只保留 CPU/GPU/内存/网络四项只读指标；HTML 原型同步删除 | `D → A`（越权已消除） | `sim/main.c:551` `build_perf()`；`sim/out/perf.png`；`sim/out/cmp-v12-perf.png` |
| 2 | WiFi 连接怎么输入密码选择 SSID | 原 `wifi` 子页只有状态展示，`netwifi` 只有 Kconfig 占位 SSID | HTML 补 5 个视图（状态 / 扫描 / 配网引导 / 手机配网页 / 结果）与 `#wifiv=` 深链；LVGL 补 `wifi-scan`、`wifi-prov` 两页；固件 `netwifi` 补扫描、NVS 凭据、SoftAP + HTTP 配网页 | `C → A` | `sim/main.c:815,840`；`firmware/hub/components/netwifi/include/netwifi.h`；`docs/UI规格说明.md` §4.2 |
| 3 | 开机按钮效果很烂，用图片按钮 + LVGL 控件做长按进度 | 原 SVG 线稿圆环在 170px 屏上辨识度差 | `sim/make_wake_img.py` 生成 72×72 RGB565 三态图片；LVGL 用 `lv_imagebutton` + `lv_arc` 作进度状态源，环由 `LV_EVENT_DRAW_MAIN` 逐点绘制；进度环对象建在图片按钮之后保证 Z 序在上。**V0.13：用户要求待机页去掉该按钮，现只在 P4 保留** | `A`（版式与控件已对齐），但**功能仍是 `B`**，见 §6.1 | `sim/wake_img.c/.h`；`sim/main.c` `wake_image_button()` / `wake_ring_draw()`；`sim/out/wake-strip.png` |
| 4 | 端口页「仅供电」「过流」字体和「5G」「480M」明显不一样 | `tile()` 对中文状态降级到 16px `font_16`，速率用 20px `fontb_20` | 删除中文降级分支；`make-fonts.py` 新增 `cjkport` 档，给 `fontb_20` 只补 13 个端口中文，两者统一 20px 粗体；HTML 删除 `.spd.cjk{font-size:16px}` | `A` | `sim/main.c` `tile()`；`sim/make-fonts.py` `PORT` / `SPECS`；`sim/out/ports.png` |

> 修正 3 特别说明：**图片按钮解决的是「控件/视觉」，不是「能不能真的开机」**。长按进度环在模拟器里由 `g_wake_state` 直接置 0/50/100 三帧，真机需要 `lv_timer` 驱动 `lv_arc_set_value()`、并在 100% 时调用 M5 的 WOL 发包——后者当前不存在。详见 §6.1。

---

## 3. 逐页功能对齐总表

图例：`A` 已对齐 / `B` 演示数据 / `C` 硬件有 UI 缺 / `D` 语义不符。

### 3.1 六个主分页（滑动 shell 的内容层）

| 页 | GUI 呈现的能力 | 规划数据源 | 当前固件接口 | 标签 | 真机落地动作 |
| --- | --- | --- | --- | --- | --- |
| P0 待机 `idle` | 时钟、日期、天气、右上 WiFi 图标与功率（**V0.13 起无开机按钮、无任何可点区域**） | M5（SNTP/天气）+ M6（在线判定） | `netwifi_is_ready()` 给 WiFi 图标；**`hostlink_is_online()` 给主机在线**（USB SOF + 6s 心跳双判据） | `B` + `C` | 接 SNTP + 天气源；在线态改读 `hostlink_is_online()`，不再以上行 USB 链路为准；唤醒入口已收敛到 P4 |
| P1 端口总览 `ports` | 6 口连接态、握手速率、电流、电压、状态色点、故障角标、**设备合计功率**、上行徽标 | M2 + M3 | `bsp_board_state()` → `hub.port[]` / `mon[0..5]` / `anomaly_mask` / `total_w`；`bsp_hub_speed_str()` | `A` | 直接绑定快照，5Hz 刷新；中文状态用 `fontb_20`；**V1.6** 起 `mon[]` 只有 6 路，`total_w == port_w` |
| P2 波形 `wave` | V/I 双曲线（副轴 4960–5040mV）、曲线下半透明绿色面积填充、峰值/均值/累计电量、端口 chip、重置 | M3 环形缓冲 | `bsp_monitor_read_all()`；`bsp_power_charge_mah()` | `A`（波形数值） / `D`（刷新率与持久化） | 见 §6.5、§6.6 |
| P3 主机性能 `perf` | CPU/GPU/内存/网络 4 指标 + 温度/型号小字 | **M6 `hostlink` NDJSON `metrics` 1Hz（USB CDC）** | `hostlink_state()` → `cpu{usage,temp,freq_mhz}` / `gpu{present,usage,temp,mem_*}` / `ram{total_gb,used_gb,percent}` / `net{up_mbps,down_mbps}`；`hostlink_is_online()` | `C` | 数据源已落地，真机 UI 改为读 `hostlink_state()`；离线时按规格显示「等待上位机」而非演示值；远程操作按钮保持删除 |
| P4 远程开机 `wol` | 目标机名称 / MAC / 广播地址 / 在线态 / 图片按钮长按 / 回执 | `components/wol` + **`hostlink` 的 `hello.mac` 自动登记** | 魔术包、目标 MAC 持久化、广播地址计算、ICMP 探测、`hello.mac` 写入均已落地；UI 显示与长按 100% 发包未接 | `B` + `C` | 见 §6.1、§6.4；MAC 三条来源：上位机 `hello` 自动登记 / 配网页手填 / Kconfig 预置 |
| P5 设置 `settings` | 6 个入口（WiFi / 天气 / 显示 / **端口状态（只读）** / 语言 / 关于） | M0 NVS | 部分有（见子页表） | 混合 | 逐子页接线 |

### 3.2 设置子页与独立页

| 页 | GUI 呈现的能力 | 当前固件接口 | 标签 | 说明 |
| --- | --- | --- | --- | --- |
| `wifi` | 当前 SSID / IP / 状态 / 扫描网络 / 手机配网 / 忘记网络 | `netwifi_get_ssid()`、`netwifi_state_str()`、`netwifi_is_ready()`、`netwifi_scan()`、`netwifi_start_provisioning()`、`netwifi_forget()` | `A` | 本次补齐；设备屏**选 SSID 不输密码**，符合规格 §4.2 |
| `wifi-scan` | AP 列表（SSID / WPA2 / 信号格 / RSSI）、选中高亮、连接/返回 | `netwifi_scan()` → `netwifi_ap_t` | `A` | 列表行与 `netwifi_ap_t` 一一对应 |
| `wifi-prov` | `192.168.4.1` 地址卡、热点名、三步流程、等待状态（V0.13 起无底部按钮） | `netwifi_start_provisioning()` / `netwifi_stop_provisioning()` / **`netwifi_get_ap_ssid()`** | `A` | 按规格 §4.2 **不放二维码**；`192.168.4.1` 是 httpd 实际地址，不是文案装饰；热点名必须读 `netwifi_get_ap_ssid()`，不能硬编码 |
| `weather` / `city` | 按 IP 自动定位 / 手动选城市、省→市两级、当前值 | **无** | `B` | 城市表是原型静态数据；无 HTTP 天气客户端、无 IP 定位 |
| `lang` | 简中 / English 切换、三行键值 | **无** | `B` | 无英文文案资源、无 NVS 语言键；切换目前只改高亮 |
| `bright` | 8 段横向亮度滑块、屏保/超时等三行设置 | `bsp_display_set_brightness(uint8_t percent)`、`bsp_display_backlight(bool)` | `A`（亮度） / `B`（其余两行） | 亮度直接映射到 0~100；屏保/超时需 M0 定时器 |
| `portpower`（**V1.7 改「端口状态」只读页**） | 6 口只读电流/状态卡 + 页脚 `6 口合计 4.26 A · 21.3 W`；卡片状态只有 `供电中 / 空闲 / 疑似限流` | `bsp_board_state()` → `mon[0..5]` / `anomaly_mask` / `anomaly_peak_ma[]`；`bsp_power_reset_charge()` | `A` | **无端口开关、无恢复供电/忽略、无跳闸阈值滑块、无自动重试**；`BSP_PORT_ILIM_A`=1.5A 与 `BSP_INPUT_BUDGET_A`=5.5A 都**不上屏**（只进文档与日志） |
| `about` | 型号/序列号/版本、固件更新入口、恢复出厂说明 | `ota_get_info()->cur_ver`；序列号需 NVS | `A`（版本） / `C`（序列号/恢复出厂） | 恢复出厂长按 2s 无实现 |
| `update-latest` / `update-avail` / `update-dl` / `update-fail` | 4 种 OTA 状态、版本号、进度条、`请勿断电`、重试 | `ota_get_info()`、`ota_check_async()`、`ota_install_async()` | `A` | `progress == -1` 必须画不确定进度条（chunked 总量未知），规格 §3.1 已写明 |
| `fault`（**V1.7 改「异常提示」只读告警页**） | 「5# 口疑似限流」卡（`峰值 1.48 A · 上限 1.50 A` + `电流接近上限，可能短路或线缆异常`）+ 右侧「建议」卡（重新插拔 / 换线 / 联系售后） | `->anomaly_mask` / `->anomaly_peak_ma[]` / `->anomaly_vbus_ref_mv` | `A` | 只读推断，**不是 `FLAG#` 硬故障位、不代表端口已断电**；已删除「恢复供电 / 忽略」按钮与「最近事件」区；**不写芯片行为**（V0.21） |

### 3.3 非页面级视图

| 视图 | 标签 | 说明 |
| --- | --- | --- |
| 分页 shell（`swipe-idle` / `swipe-mid` / `swipe-p1` / `swipe-p3`） | `A`（架构） | 状态栏 `g_header` 与页码点 `g_dots` 常驻，只有 `g_pages` 整页平移；停在待机页时状态栏只留 WiFi 图标。**仅在模拟器，真机 3 页窗口 + 手势吸附尚未合入固件** |
| `wake-0` / `wake-50` / `wake-done` | `A`（控件） / `B`（动作） | 图片按钮 + `lv_arc` 进度三态，见 §6.1 |

---

## 4. 已落地接口 ↔ GUI 字段映射表

真机 UI 抽取时按这张表绑定，不要直接读 I2C（规划书 §6.1：M4 只消费快照）。

| GUI 字段 | 固件接口 | 类型 | 刷新 | 备注 |
| --- | --- | --- | --- | --- |
| 端口连接/速率 | `bsp_board_state()->hub.port[i].connected/.speed` + `bsp_hub_speed_str()` | `hub_port_t` | 5Hz 状态 / 2Hz 速率 | `bsp_hub_poll_rates()` 需先 `bsp_hub_enable_speed_monitor(true)` |
| 端口电流/电压/功率 | `bsp_board_state()->mon[i].current_ma/.vbus_mv/.power_mw` | `mon_sample_t` | 5Hz | **V1.6 起只有 6 路**：ch0~5 = 1#~6# 用户口，无 ch6/ch7；失效片对应通道 `valid=false` 必须显示 `--` |
| 设备合计功率 / 端口合计 / 预算告警 | `->total_w` / `->port_w` / `->budget_alarm` | `float` / `bool` | 1Hz 快照 | **V1.6**：只测 6 个用户口，`total_w == port_w`，不再叠加 `BSP_SYS_BASE_W` 系统自耗；`budget_alarm` 降为 `Σ6口 + 0.72A > 5.5A` 的**估算判据**，UI 需标注「预算估算」。硬件兜底为 CH217A 逐口限流 + 适配器过流保护 |
| 异常角标 / 异常提示页 | `->anomaly_mask` / `->anomaly_peak_ma[]` | bit0~5 = 1#~6#（bit6 恒 0） | 5Hz | **V1.7 只读推断**：依据 INA3221 电流 + 相对 VBUS 压降；CH217A 自主限流，ESP32 不读 `FLAG#`、不控制电源 |
| ~~端口开关~~ | **V1.7 已删除**（`bsp_board_set_port_power` 不存在） | — | — | 端口电源由 CH637W `PWREN1#/2#` 组级直驱 `EN#`；`FLAG#` 只汇入 `OVCUR1#/2#` 上报主机 |
| 累计电量 | `bsp_power_charge_mah(int port)` | `uint32_t` | 5Hz 累积 | **仅 RAM**，见 §6.6 |
| 上行徽标 `上行 5G` | `->hub.upstream_u3 / upstream_u2` | `bool` | 5Hz | 这是**USB 链路速率**，不是主机在线权威，见 §6.4 |
| 亮度滑块 | `bsp_display_set_brightness(uint8_t)` | `esp_err_t` | 事件 | 0~100 |
| 背光开关 | `bsp_display_backlight(bool)` | `esp_err_t` | 事件 | 待机策略用 |
| WiFi 图标 / 状态行 | `netwifi_is_ready()` / `netwifi_state_str()` | `bool` / `const char*` | 轮询 | 唯一联网判据 |
| AP 列表 | `netwifi_scan(netwifi_ap_t*, max, timeout_ms)` | `int` | 事件 | 按 RSSI 降序，最多 `NETWIFI_SCAN_MAX=12` |
| 连接 / 忘记网络 | `netwifi_apply_config()` / `netwifi_forget()` | `esp_err_t` | 事件 | 凭据写 NVS 命名空间 `netwifi`，key `ssid`/`pass` |
| 配网热点 | `netwifi_start_provisioning()` + `netwifi_get_ap_ssid()` | `esp_err_t` / `const char*` | 事件 | SoftAP `USBHub-XXXX`，由 `esp_read_mac(ESP_MAC_WIFI_STA)` 取 MAC 末两字节派生（`3F2A` = `3F:2A`）；httpd `192.168.4.1`，`POST /connect`。GUI 显示热点名必须调 `netwifi_get_ap_ssid()` |
| 开机目标 MAC | `wol_get_target()` / `wol_target_str()` | `esp_err_t` / `const char*` | 事件 | NVS `wol/mac` → 回退 Kconfig `WOL_TARGET_MAC`；未配置返回 `--`，P4 应显示「未设置 · 去配网页添加」并置灰按钮 |
| 开机广播目标 | `wol_bcast_str()` | `const char*` | 事件 | 按 STA 的 `ip & mask \| ~mask` 算定向广播并附 `:9`，**不要写死 `192.168.1.255`** |
| 发送魔术包 | `wol_send()` / `wol_send_async()` | `esp_err_t` | 事件 | P4 长按 100% 必须调 **async** 版；同步版会阻塞约 200ms，不能放 LVGL 事件回调 |
| 主机在线（辅助） | `wol_ping(host, timeout_ms)` | `bool` | 事件 | ICMP Echo，基于 `esp_ping`；辅助判据，不替代 M5 的 6s 心跳 |
| 配网页合并设置 | `netwifi` 配网页 `POST /connect` 的 `mac` 字段 | — | 事件 | SSID / 密码 / 开机 MAC 同页提交；`wol_parse_mac()` 校验 + `wol_set_target()` 写 NVS；**MAC 非法不回滚 WiFi 配置** |
| **主机在线（权威）** | `hostlink_is_online()` | `bool` | 事件 + 6s 超时 | `usb_serial_jtag_is_connected()` 靠 SOF 判真实主机，接充电宝不算；再叠加「距上次 `metrics` > 6000ms 判离线」。`上行 5G` 只作链路速率展示，不再当在线判据 |
| **性能页四指标** | `hostlink_state()` → `cpu` / `gpu` / `ram` / `net` | `hostlink_state_t` | 1Hz（`metrics` 帧） | CPU 型号/占用/温度/频率、GPU 占用/温度/显存、RAM 容量/占用/百分比、上下行速率。**无独显时 `gpu.present=false`**，UI 需隐藏或显示「无独显」；解析 `gpu.0.usage` 前先清空 `present`，不能沿用上一帧 |
| **上位机身份 / 目标 MAC 自动登记** | `hostlink_state()->host/.ip/.bcast/.agent/.has_mac/.mac` | `hostlink_state_t` | `hello` 事件 | `hello.mac` 经 `wol_parse_mac()` + `wol_set_target()` 写 NVS，优先级高于配网页手填（后到者覆盖）；`bcast` 只作展示，实际发包广播由设备按 STA 网段自己算 |
| **配置下发（SSID/密码/MAC）** | `cfg` 帧 → `netwifi_apply_config()` + `wol_set_target()` | — | 事件 | 上位机 `usbhub_agent.py --cfg` 或 `cfg` 帧；**`pass` 缺省 = 保留旧密码（传 `NULL`），`pass:""` = 开放网络**，两者语义必须区分 |
| **远程指令下发** | `hostlink_send_cmd(op, delay_s)` → `cmd` / `ack` | `esp_err_t` | 事件 | 上位机 `on_cmd()` 先回 ACK 再延时执行，保证拔线前 ACK 可达；**UI 入口未定稿，性能页不得放按钮**，见 §0.3 |
| **设备 → 上位机状态** | `send_state()` → `state` 帧 | — | 2s 周期 | 端口/功率/`anom` 只读摘要（**V1.7**：`fault` → `anom`），上位机侧目前只收不展示 |
| OTA 四态 | `ota_get_info()` (`state/progress/cur_ver/new_ver/notes/err`) | `ota_info_t` | 200ms 轮询 | `progress=-1` = 总量未知 |
| 检查更新 / 立即更新 | `ota_check_async()` / `ota_install_async()` | `void` | 事件 | 非阻塞 |

---

## 5. 未落地能力清单（按模块）

| 模块 | 规划职责 | 当前状态 | 受影响 GUI |
| --- | --- | --- | --- |
| M4 屏幕 UI | QSPI 面板驱动、触摸、LVGL 页面与导航、数据绑定 | 仅 `sim/` 模拟器；固件无 `components/ui/`，`CONFIG_BSP_ENABLE_DISPLAY=n` | 全部 27 个视图 |
| M5 WiFi / WOL | SNTP、天气拉取、mDNS、魔术包发送、主机在线判定 | `netwifi`（STA + 配网）+ `wol`（魔术包 / 目标 MAC / ICMP 探测）已落地；**无 SNTP / 天气 / mDNS / 6s 心跳 / UI 接线** | P0、P4、weather、city、状态栏在线态 |
| M6 上位机通信 | **USB CDC**（ESP32-S3 USB-Serial-JTAG）NDJSON、心跳、`hello` 自动登记 MAC、`metrics` 1Hz、`cfg` 配置下发、`cmd`/`ack` | **固件侧已落地**：`components/hostlink`（`hostlink.c` / `json_lite.c` / Kconfig / sdkconfig 关次 console）+ `main.c` 接入；**PC 侧已落地**：`host/usbhub_agent.py` + 开机自启脚本。**未真机实测收发包、未接 UI** | P3 四指标、P0 主机状态、P4 MAC 自动登记、FR-10 指令通道 |
| M0 公共基础 | 事件总线、状态机、NVS 配置、看门狗、掉电检测、OTA | 有 OTA + NVS（netwifi / wol / hostlink 共用）；无统一状态机/事件总线/看门狗/掉电检测 | 恢复出厂、屏保；**V1.7：过流策略 / 总预算上限 / 低压保护 / 故障事件日志整条作废** |

> 规划书 §7.3 的 NDJSON `hello` 帧让 PC 上报 `mac` 与 `bcast`。**V0.14 起该帧已被 `hostlink` 的 `on_hello()` 消费**（校验后写 `wol/mac`），因此 WOL 目标 MAC 现有三条来源：上位机 `hello` 自动登记、配网页手动填写、Kconfig 出厂预置，优先级为「后写入者覆盖」。仍未完成的只是把 `wol_target_str()` 显示到 P4 页面上。
>
> **传输层变更**：M6 原规划是 TCP 23333 服务端，用户确认上位机走 USB CDC 后改为 USB-Serial-JTAG（VID `0x303A` / PID `0x1001`）。帧定义 `hello`/`metrics`/`cmd`/`ack`/`bye` 一字未改，另新增 `cfg` 帧承载 SSID / 密码 / 开机 MAC。完整契约见 `docs/上位机协议规范.md`。

---

## 6. 语义不符与风险项（重点）

### 6.1 长按开机按钮：控件已对齐，动作没有（最高风险）

`B` + `D`（V0.13 更新）。控件与视觉已对齐，且**魔术包发送代码现在存在**（`components/wol/wol_send_async()`），但 P4 长按 100% 仍没有调用它——模拟器三帧只是 `g_wake_state` 置值。所以「用户点满 1.5 秒 → 真的唤醒」这条链路仍未打通，`D` 标签保留。

落地前必须补齐：建立真机 `components/ui/` → P4 调 `wol_target_str()` / `wol_bcast_str()` 显示目标 → 长按 100% 调 `wol_send_async()` → 可选 `wol_ping()` 轮询做回执。未配置 MAC 时按钮置灰。**在此之前不要让原型截图给用户造成「已经能用」的印象。** 规划 FR-08 的 S5 状态 50 次唤醒成功率 ≥95% 仍需真机实测。

### 6.2 性能页 4 指标仍是假数据（但数据源已就绪）

`C`（V0.14 由 `B` 降级为"接口就绪、未接线"）。`i7-13700 / 58°C / RTX 4070 / 63°C / 11.4 / 32 GB / ↑0.8 ↓12.4` 仍全部硬编码在 `sim/main.c`。规划 FR-09 要求 1Hz 刷新且断线自动重连，M6 的 `metrics` 帧现在**已经存在**：`hostlink` 的 `on_metrics()` 把 CPU/GPU/RAM/网络写进 `hostlink_state_t`，上位机 `usbhub_agent.py` 每 1s 推一帧，实测帧长 343 B（< 2048 B 上限）。

剩下的工作只是真机 UI 接线：把 `build_perf()` 的 7 个数值改成读 `hostlink_state()`，并在 `hostlink_is_online()==false` 时显示「等待上位机」而非演示值。**在接线完成前，模拟器截图仍不得当作真实读数展示。** 另注意 `gpu.present`：无独显时上位机发 `[]`，解析前必须清空，否则会沿用上一帧的 `present=true`。

### 6.3 待机时钟与天气无时间源

`B` / `D`。`23:14`、`11/30 周一`、天气卡均为静态。规格 FR-07 要求「断网时仍显示本地时间与离线提示」——这隐含需要 RTC 或至少上电后 SNTP 校时 + 本地计时。当前固件两者都没有，断网即无正确时间。

### 6.4 「主机离线」判据不自洽 → 已提供权威判据，UI 未改

`C`（V0.14 由 `D` 降级）。规划书 §6.1 明确写：「主机在线判定是唯一权威，M2 的 SMBus 上行已连接只作辅助（PC 睡眠时 USB 链路可能仍在）」。V0.12 审计时状态栏 `上行 5G` 徽标与 WOL 页「已关机」都只能来自 `hub.upstream_u3/u2`，PC 睡眠但 USB 未断时会误判在线。

V0.14 起 `hostlink_is_online()` 提供了双判据：① `usb_serial_jtag_is_connected()`——靠 USB **SOF 包**判断真实主机连接，插充电宝/电源不算；② 距上次 `metrics` 帧 > `CONFIG_HOSTLINK_OFFLINE_TIMEOUT_MS`（6000 ms）判离线。两者同时成立才算在线，正好覆盖「PC 睡眠但 USB 供电仍在」这个坑。**剩余动作**：真机 UI 把在线文案改读 `hostlink_is_online()`，`上行 5G` 退回纯链路速率展示。

### 6.5 波形刷新率：规格 20Hz vs 采样 5Hz

`D`。`docs/USB3-Hub-项目规划.md` §7.4 写 P2 波形「20Hz 滚动」，但 `bsp_board.h` 注释明确是 **5Hz 电压电流 / 1Hz 快照**。20Hz 只能靠重复帧或插值，不是真实 20Hz 采样。规格需改成「5Hz 数据 + 20Hz 重绘」或把采样提到 20Hz（后者会让 I2C 占用从约 1.6% 升到约 6.6%，见 `docs/双核与资源分配.md`）。

### 6.6 累计电量缺 NVS 持久化

`D`。`docs/UI规格说明.md` §4.5 要求「每 5 分钟写 NVS；掉电最多丢 5 分钟」，并定义了长按重置。而 `bsp_power_charge_mah()` 只返回 RAM 累计值，`bsp_power_accumulate()` 也只在内存累加，**没有任何 NVS 写入**，掉电即清零。这是规格与实现直接冲突，需在 M0 补持久化任务。

### 6.7 限流档位与软件阈值：V1.7 整条作废

`A`（已规避且已删除）。`BSP_PORT_ILIM_A = 1.5f` 由 CH217A 的 `ISET` 电阻决定，软件改不了；规格 §4.4 早已禁止 UI 放「电流滑块」。**V1.7 更进一步**：用户决定 ESP32 不再控制端口电源、删除 AW9523B，于是「单口开关 / 过流后自动重试 / 总预算上限延迟上电 / 低压保护主动降额 / 软件跳闸阈值 / 过流锁定」这些**执行器整条作废**——不需要 M0 状态机，也不允许再画进 UI。

现在的 `portpower` 是「端口状态」只读页，`fault` 是「异常提示」只读告警页；唯一的动作只剩**长按重置累计电量**（只动 RAM，由 `bsp_power_reset_charge()` 提供）。`current_anomaly.h` 依据 INA3221 逐口电流与相对 VBUS 压降输出 `anomaly_mask`，只是「疑似限流」提示位，**不是 `FLAG#` 硬证据、不代表端口已断电**。UI 文案必须写「疑似」，不得出现「已过流 / 已断电 / 恢复供电」。

> 新增硬规则（V1.7）：**只读架构下不得画端口开关、恢复供电、忽略、跳闸阈值滑块、自动重试等任何执行器**；GUI 只能展示硬件自主行为的结果。这是「GUI 不得出现固件未落地的能力入口」在纯观测架构下的直接推论。

### 6.8 其他

| 项 | 标签 | 说明 |
| --- | --- | --- |
| 语言切换 | `B` | 无英文文案资源、无 NVS 语言键；`lang` 页只改选中高亮 |
| 城市表 | `B` | 静态数据；规格 §6 待确认项「城市表到区县」未定 |
| `ota_mark_valid()` 时机 | `C` | `ota.h` 注释要求「UI 起来 + 屏亮 + I2C 自检通过后」再调用，但 `main.c` 目前是开机 30s 定时调用，等于提前关掉回滚保护（无 UI 时无从自检） |
| 恢复出厂 | `C` | `about` 页有「长按 2s」说明，无实现；**V1.7 起 `fault` 页已删除「最近事件」区，不再需要故障事件日志** |
| 屏保 / 超时 | `C` | `bright` 页两行设置无 M0 定时器支撑 |
| 序列号 | `C` | `about` 页 3 行键值无 NVS 来源 |
| HTTPS manifest 域名 | `B` | `ota.example.com` 仍是占位，量产需真实服务器与证书 |
| 真机分页手势 | `C` | 只有模拟器 `swipe` shell；3 页窗口 + 吸附 + 掉帧保护未合入固件 |

---

## 7. 验证记录（V0.12 – V0.16）

### 7.1 V0.13 及以前

| 项 | 结果 |
| --- | --- |
| 字库字符集 | `extract_symbols.py` 改为**剥离注释后**提取：`677 → 355` 个非 ASCII 字符，剔除 322 个（约 48%）仅存在于注释的字符（`← § ≈ ─ │ └ ├` 等已确认只在注释中）。配网页新增「填」等 2 字 |
| 字库档位 | **13 套**；`fontb_20` 与新增 `fontb_16p` 均用 `cjkport`（ASCII + 13 个端口中文），中文改 **`Dengb.ttf` 粗体**，与西文 Semibold 字重一致 |
| 字库体积 | `size` 的 **`text` 列**合计 **279.9 KB**（13 套，V0.13 新增 `fontb_16p`，V0.13 补充 2 新增 2 汉字；此前误用 `bss` 列 `$3` 得到 `0.0 KB`；`$1` 才是只读字形数据）。`sim.exe text` = 944,504 B |
| 全量渲染 | `./build/sim.exe` 输出 **27 帧**（含 `wifi-scan`、`wifi-prov`、`wake-0/50/done`、4 帧 swipe），全部 560×170 |
| 截图复核 | `ports.png` 中文状态与速率**字重一致**；`idle.png` 已无开机按钮且 WiFi/功率不重叠；`wifi-prov.png` 地址卡两行不溢出、三行流程不裁切、无底部按钮、第 2 行「选网络 + 填密码 + 开机 MAC」完整；`v13-wifiphone.png` 六个控件（网络/密码/显示/MAC/返回/连接）全在 170px 内；`wake-50.png` 进度环连续半圆无断裂；HTML 与 LVGL 头部标题一致；**27 帧零方框缺字** |
| 对比图 | 新增 5 张 `cmp-v13-*.png`（idle/ports/wifi/wifi-scan/wifi-prov）+ 7 张 `docs/shots/v13-*.png` + `wake-strip.png`；V12 对比图保留作历史对照。配网页合并 MAC 后 `v13-wifiprov.png` / `v13-wifiphone.png` / `cmp-v13-wifi-prov.png` 已重生成 |
| 固件编译 | `idf.py build` 通过；`usbhub.bin` = **1,006,000 B**（V0.13 补 MAC 派生后 1,006,048 B → 合并 WOL 组件/配网字段后 1,006,000 B），4MB OTA 槽剩余约 76%。`CONFIG_WOL_*` 已进 `sdkconfig`（端口 9 / 重发 3 次 / 80ms / 目标 MAC 空 / 开机自检关闭） |

> `sim/out/*.ppm` 目录里共 31 个 PPM，其中 4 个是历史帧（如旧理解的 `slide-mid.ppm`）。当前 `sim.exe` 实际产出 27 帧，文档中的「27 帧」以此为准。

### 7.2 V0.14（上位机 / USB CDC）

| 项 | 结果 |
| --- | --- |
| 协议契约 | 新建 `docs/上位机协议规范.md` V1.0，10 章：传输层选型、物理层分工、帧格式与 4 条容错规则、12 种帧定义、5 类时序、解析器约束、安全、版本兼容、与 TCP 方案关系、待确认 4 项 |
| 固件组件 | 新建 `components/hostlink`（6 文件）：`hostlink.c`（RX 任务 / 帧分发 / `state` 定时 / TX 互斥）、`json_lite.c`（手写取值器）、`Kconfig`、`hostlink.h`、`json_lite.h`、`CMakeLists` |
| console 配置 | `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y` 已写入 `sdkconfig.defaults` 与 `sdkconfig`，并核对 `# CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG is not set`。**这是 CDC 数据通道能用的前提**：次 console 若开在 USJ 上，`ESP_LOG` 字节会混进 NDJSON 导致解析错位 |
| 组件依赖 | `hostlink` 的 `REQUIRES` 含 `bsp netwifi wol esp_driver_usb_serial_jtag esp_app_format nvs_flash esp_timer`；`netwifi` 因新增 `esp_read_mac` 补 `esp_hw_support` |
| 密码语义 | `netwifi_apply_config(ssid, NULL)` 保留旧密码、`""` 显式设开放网络；新增 `netwifi_has_password()`。**不区分这两个语义，上位机改个 SSID 就会把密码抹掉** |
| 固件编译 | `idf.py build` 通过（328 目标全量）；`usbhub.bin` = `0xf9ba0` = **1,022,368 B**，4MB OTA 槽剩余 `0x306460`（**76% free**） |
| `json_lite` 单测 | `host/test_json_lite.c` 7 组用例（真实 metrics 帧 / 空 gpu 数组 / 字符串含冒号逗号 / 转义 / 字符串不当数字 / bool / 短缓冲截断）用 host gcc 编译运行，**19 个断言全部 PASS（0 failures）** |
| 单测抓到的真 bug | `find_key()` 不认对象边界：查 `cpu.temp` 时越过 cpu 的 `}` 一路扫到后面 `gpu` 的 `"temp":63`，把不存在的键当成存在 → 性能页会显示上一帧残留温度。已加 `depth` 层级判定，遇本层 `}` 立即返回 `NULL` |
| PC 端 | `host/usbhub_agent.py`（约 570 行）：串口枚举与 `pong` 探测、1Hz 遥测、`cfg` 下发、`cmd` 执行、断线重连；`requirements.txt` / `config.example.json` / `run.bat` / `README.md`（6 章） |
| PC 端验证 | 系统 Python 3.12 下 `py_compile` 通过；`--list` 正确列出 6 个蓝牙 COM 口（无 ESP32 接入，符合预期）；`--help` 正常；`cpu_model()` = `AMD Ryzen 7 7745HX with Radeon`、`primary_mac()` = `1C:83:41:CD:5E:2D`、`local_ip()` = `192.168.10.3`、`gpu_snapshot()` = RTX 4070 Laptop 8188/1418 MB；`hello`/`metrics`/`cfg` 帧长 162/343/82 B 全为合法 JSON |
| 开机自启 | `install_autostart.ps1` / `uninstall_autostart.ps1`：`pythonw.exe` + `-AtLogOn` + `PT10S` 延迟 + `-RestartCount 3`，并预检 `serial`/`psutil`。**语法检查通过，尚未实际注册任务验证** |
| 已修 PC 端 bug | ① `--list` 遇到无 VID/PID 的串口 `TypeError: unsupported format string passed to NoneType`；② 计划任务用的是系统 Python 3.12 而依赖装在 WorkBuddy 内置 3.13，导致静默退出；③ `cpu_model()` 先取 `platform.processor()` 就返回，`py-cpuinfo` 永远走不到（Windows 只给 `AMD64 Family 25 Model 97 Steppin`） |

---

### 7.3 V0.16（V1.7 只读架构）

| 项 | 结果 |
| --- | --- |
| 用户拍板 | 「去掉 ESP32 控制 USB 电源，去掉 GPIO I2C 扩展芯片，ESP32 只读取连接状态，不影响硬件限流」；三项选择：`PWREN#` 组级直驱、`保留只读电流异常提示`、故障页`改为只读告警` |
| BSP | 新增 `current_anomaly.h`（纯 C、无 IDF 依赖）；`bsp_power.c` 重写为纯 mAh 计量（删 `bsp_power_init` / `set_port` / `get_faults`）；`bsp_board.c` 删 `over_current_policy()` 与逐口上电，新增 `update_anomaly()`；`bsp_pins.h` 删 `BSP_ADDR_AW9523B` / `BSP_EXP_INT` |
| 采样 | `bsp_monitor.c` 零点标定新增 `ZERO_CAL_IDLE_MAX_MA = 50`，带载通道跳过零点平均（EN# 由 CH637W 管，启动时端口可能已带电）；INA3221 alert 确认全部 open-drain、本板不接 MCU、不作为保护路径 |
| 协议 | `hostlink.c` `state.fault` → `state.anom`；`usbhub_agent.py` 用 `o.get("anom", o.get("fault", 0))` 兼容旧帧；`docs/上位机协议规范.md` §4.9 加不兼容说明 |
| 单测 | 新增 `host/test_current_anomaly.c`，**28 项断言 0 failed**（去抖/磁滞/整机压降不误报/双口限流/失效片/边界值/峰值/reset/空指针） |
| 固件编译 | `idf.py reconfigure` + `idf.py build` 通过，`usbhub.bin` = `0xf9e30` = **1,023,536 B**，4MB OTA 槽约 76% free |
| UI | HTML 原型与 `sim/main.c` 的 `portpower` / `fault` 全面只读化；删除开关、恢复供电/忽略按钮与 JS handler；**收尾又删掉 LVGL `fault` 页残留的「最近事件 / WiFi 断开，12 秒后自动重连」演示假数据**（事件环形缓冲并未实现，HTML 原型本就没有该区），使两版版式一致；重跑 `extract_symbols.py` / `make-fonts.py` / `make-fonts.sh` / CMake / Ninja；`portpower.png` / `fault.png` 复核无 tofu；全量 **31 帧**渲染通过 |
| 字库 | 可见汉字 361，13 套字库 `text` 段合计 **290,448 B = 283.6 KB**（V0.13 为 279.9 KB，V1.7 新文案引入新汉字） |
| 上位机 | `py_compile` / `--help` 通过；`state.anom` 日志语义已同步 |

---

## 8. 落地检查清单（DoD）

真机 UI 抽取前，逐项打勾；未打勾的不得进入量产 UI。

- [ ] 建立 `firmware/hub/components/ui/`，把 `sim/main.c` 的页面构建函数按「进页创建、离页销毁」移植；`CONFIG_BSP_ENABLE_DISPLAY=y` 并验证 AXS15231E 硬件横屏
- [ ] 接 `bsp_board_state()` 快照，完成 §4 全部 `A` 字段绑定；UI 不得直接读 I2C；**V1.7：异常态读 `anomaly_mask`、端口页只读、不得画电源执行器**
- [ ] 实现 M5 剩余部分：SNTP + 本地计时兜底、天气客户端、mDNS、6s 心跳在线判定（**WOL 魔术包 / 目标 MAC 持久化 / ICMP 探测已由 `components/wol` 落地**，剩下的是接进 UI 与长按动作）
- [x] ~~实现 M6~~ **已完成**：`components/hostlink`（USB CDC / NDJSON / `hello` 自动登记 MAC / `metrics` 1Hz / `cfg` / `cmd`+`ack`）+ `host/usbhub_agent.py`；传输层为 USB CDC 而非原规划的 TCP 23333
- [ ] M6 真机实测：插拔 USB 验 `usb_serial_jtag_is_connected()`、断心跳 6s 判离线、`cfg` 下发后 NVS 落盘、`cmd` ACK 时序
- [ ] `cfg`/`cmd` 的 UI 入口定稿（性能页不得放远程操作；入口位置未定前不得画按钮）
- [ ] WOL 长按 100% 后真实发包并有回执；未完成前按钮置灰
- [ ] 性能页 4 指标接 `hostlink_state()`；离线时显示「等待上位机」；`gpu.present=false` 需隐藏显存行
- [ ] 状态栏在线态改用 `hostlink_is_online()`，`上行 5G` 只作为链路速率展示
- [ ] 累计电量按规格 §4.5 每 5 分钟写 NVS + 长按重置
- [ ] 明确波形刷新口径：5Hz 数据 / 20Hz 重绘，或重新核算 I2C 开销
- [ ] `ota_mark_valid()` 改为自检通过后调用；HTTPS manifest 换真实域名与证书
- [ ] 补 M0 剩余：恢复出厂、屏保定时器（**V1.7：过流后策略 / 总预算上限 / 低压保护 / 故障事件日志整条作废，不再需要这部分状态机**）
- [ ] 语言资源与 NVS 键；城市表范围按规格 §6 待确认项定稿
- [ ] 真机分页：3 页窗口 + 手势吸附 + 掉帧保护；状态栏与页码点常驻
- [ ] 上线前回归：逐页对照本文 §3，确认无 `D` 类语义不符、无 `B` 类功能被当成可用入口

---

## 变更记录

| 版本 | 日期 | 内容 |
| --- | --- | --- |
| V0.12 | 2026-12-01 | 首次审计。对应用户 4 项修正；建立四类标签；明确「GUI 不得出现固件未落地的能力入口」；记录字库/渲染/编译验证数据 |
| V0.13 | 2026-12-01 | 用户 3 项视觉修正：待机页去掉开机按钮（唤醒入口收敛到 P4）、端口中文改 `Dengb` 粗体并新增 `fontb_16p`、配网引导页改单列并删除无法执行的「打开手机配网页」按钮；字库 12→13 套 / 278.8 KB / 353 汉字；基准图 `v13-*` 与 `cmp-v13-*` |
| V0.13 补充 | 2026-12-01 | 用户追问 `USBHub-3F2A` 的 `3F2A` 来源，发现它是硬编码占位；改为由 `esp_read_mac(ESP_MAC_WIFI_STA)` 派生，新增 `netwifi_get_ap_ssid()`，`CONFIG_NETWIFI_AP_SSID` 改为前缀语义，原型值保留作示例并注明出处 |
| V0.13 补充 2 | 2026-12-01 | 移植根目录 `wol/` 已验证的 MicroPython/Flask 方案为 `components/wol`（魔术包 / NVS MAC / 定向+全局双广播 / `esp_ping`）；按用户要求把**开机 MAC 输入并入 SoftAP 配网页**，SSID/密码/MAC 一次填完；新增 `wol_target_str()` / `wol_bcast_str()`；字库 355 汉字 / 279.9 KB；`idf.py build` 通过。§1/§3.1/§4/§5/§6.1/§7/§8 已同步 |
| V0.14 | 2026-12-01 | 用户要求「上位机通过 USB CDC 连接 ESP32，设置 SSID/密码/MAC，播报性能信息，开机启动」。M6 由「零代码」转为已落地：`docs/上位机协议规范.md` V1.0 + `components/hostlink`（USB CDC / NDJSON / `json_lite` / 心跳 / `cfg` / `cmd`+`ack`）+ `host/usbhub_agent.py` + 开机自启脚本；传输层 TCP → USB CDC；`CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`；`netwifi_apply_config` 密码 `NULL`/`""` 语义分离。§0.1/§0.3/§1/§3.1/§4/§5/§6.2/§6.4/§7/§8 已同步。`usbhub.bin` 1,022,368 B，`json_lite` 19 断言全通过，发现并修掉 `find_key()` 越界匹配 bug |
| V0.15 | 2026-12-01 | `bsp_monitor.c` 落地为 INA3221×2 / 6 通道驱动；新增硬约束「某片 INA3221 失联时其 3 个通道 `valid=false`，UI 必须显示 `--` 而非 `0.00A`」 |
| **V0.16** | **2026-12-01** | **V1.7 只读架构**：用户拍板去掉 ESP32 端口电源控制与 AW9523B，`PWREN1#/2#` 组级直驱 `EN#`、`FLAG#` 只汇入 `OVCUR1#/2#`；L3 软件断电/跳闸阈值/重试/延迟上电整条作废。`bsp_state_t.fault_mask` → `anomaly_mask`，`state.fault` → `state.anom`。`portpower` 改「端口状态」只读页、`fault` 改「异常提示」只读告警页，删除端口开关 / 恢复供电 / 忽略 / 自动重试 / 跳闸阈值滑块等全部执行器；新增「只读架构下不得画执行器、文案必须写疑似」硬规则。§0.1/§1/§3.1/§3.2/§4/§5/§6.7/§7.3/§8 已同步。验证：`host/test_current_anomaly.c` 28 断言 0 failed、`idf.py reconfigure` + `build` 通过（`usbhub.bin` = `0xf9e30` = 1,023,536 B）、字库 361 汉字 / 283.6 KB、`sim` 全量 31 帧零 tofu、`py_compile` / `--help` 通过 |
| **V0.17** | **2026-12-02** | **文案边界**：删除界面上 6 类实现细节（芯片型号 / 电气行为 / 算法判据 / 动画参数 / 重建方式 / 设计取舍），改为用户可感知信息（`6 口合计 4.26 A · 21.3 W`、`峰值 1.48 A · 上限 1.50 A`、`建议：重新插拔 / 换线 / 联系售后`）。规格 §2.0 新增「文案边界」硬规则表 |
