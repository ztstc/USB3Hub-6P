# USB3.0 智能 Hub 固件（V1.7）

> **2026-12-25 / 0.9.8**：两个 DeepSeek 余额页新增 DSH 工作状态胶囊（`DSH 工作中` / `DSH 空闲` / `DSH 离线`），由局域网 UDP 19821 心跳驱动；协议、配置与真机截图见
> [`docs/DSH工作状态-HUB显示-2026-12-25.md`](../../docs/DSH工作状态-HUB显示-2026-12-25.md)。新增组件 `components/dsh_status/`，HID 调试回读命令 `{"t":"dbg","cmd":"dsh"}`。

ESP32-S3 + CH637W + **INA3221×2（6 通道）** + **YDP302BT003-V1A** 3.02 英寸 170×560 横屏（AXS15231E，QSPI 40MHz；[厂商版本页](https://github.com/osptek/display-tft-3.02inch-170x560/tree/main/versions/YDP302BT003-V1A)）。
本目录包含板级支持包、WiFi/配网、WOL、USB CDC 上位机链路、OTA 与冒烟测试；
LVGL 页面已合入 `components/ui/`（6 主页面 + 10 子页），并在真机上通过
**截图 + 触摸注入的自动化回归**（见 `docs/自动化测试通道-2026-12-10.md`）。

> V1.6 产品定义：只采集与展示「连接设备的电流」，测量点固定为 6 个用户口，
> 取消输入总电流与上行 VBUS 两个测量点。详见 `docs/BOM与成本核算.md §5.1`。
>
> **V1.7 架构变更（当前基准）**：**ESP32 不再控制任何端口电源，删除 AW9523B GPIO 扩展芯片**。
> 6 路 CH217A `EN#` 由 CH637W `PWREN1#/2#` 组级直驱，`FLAG#` 只汇入 `OVCUR1#/2#` 上报主机；
> L3 软件断电 / 跳闸阈值 / 重试 / 延迟上电整条作废，只保留 `current_anomaly.h` 的「疑似限流」
> **只读推断位**（`anomaly_mask`）。I2C0 只剩 INA3221×2（0x40/0x41），GPIO2 释放。
> `bsp_power.c` 现为纯 mAh 计量，`bsp_board_set_port_power()` / `bsp_power_get_faults()` 已删除。
> 详见 `docs/USB3-Hub-项目规划.md` V1.7 变更块与 `docs/BOM与成本核算.md §5.3`。

## 1. 目录

```
firmware/hub/
├── CMakeLists.txt
├── sdkconfig.defaults        # N16R8 / Octal PSRAM 80MHz / 16MB Flash
├── partitions.csv            # 双 OTA 分区
├── main/main.c               # 冒烟测试：串口打印 6 口状态 + 各模块状态
└── components/
    ├── bsp/
    │   ├── include/
    │   │   ├── bsp_pins.h        # 引脚定义（投板前必须与原理图核对）
    │   │   ├── bsp_board.h       # 初始化编排 + 统一状态快照
    │   │   ├── bsp_hub.h         # CH637W SMBus
    │   │   ├── bsp_monitor.h     # INA3221 ×2 / 6 通道
    │   │   ├── ina3221_conv.h    # 寄存器原值 → V/I/P 纯换算（PC 可单测）
    │   │   ├── bsp_power.h       # 只读累计电量 mAh（V1.7 起不再控制电源）
│   │   ├── current_anomaly.h # 只读「疑似限流」推断层（纯 C）
    │   │   └── bsp_display.h     # AXS15231E 横屏
    │   ├── src/…
    │   └── Kconfig               # 分流阻值 / AVG / 转换时间 / 零点标定 / 限幅
    ├── hostlink/                 # USB CDC NDJSON 上位机链路
    ├── netwifi/                  # STA + NVS 凭据 + SoftAP + HTTP 配网页
    ├── wol/                      # 魔术包 + esp_ping
    └── ota/                      # HTTPS OTA + 回滚确认
```

## 2. 关键设计决定

| 点 | 做法 | 原因 |
| --- | --- | --- |
| 采样主选 | INA3221 ×2 @ `0x40`/`0x41`，6 通道覆盖 6 个用户口 | 用户确认「mA 级够用、只测输出电流」；两片直挂 I2C0，**不再需要 TCA9548A**，一轮全采样只要 2 次 I2C 事务 |
| 换算 | `ina3221_conv.h`：shunt 5 µV/raw LSB、bus 1 mV/raw LSB、`I = Vshunt / R`、`P = Vbus × I` | INA3221 **无 CAL、无功率寄存器**，旧 INA226 的 `CAL=2048` / `INA_REG_POWER` 全部作废 |
| 零点标定 | `bsp_monitor_init()` 采 8 次 shunt 求平均，**带载通道跳过** | **V1.7**：`EN#` 由 CH637W `PWREN#` 管，启动时端口可能已带电；`ZERO_CAL_IDLE_MAX_MA = 50` 过滤 >±50mA 的通道，避免把设备电流标定成负偏移，补偿 ±80 µV 输入失调 |
| 两路 I2C 分工 | **V1.7**：I2C0 = INA3221×2（`0x40`/`0x41`，仅此两片）；I2C1 = CH637W SMBus(`0x16`) | 采样与 SMBus 分属两个控制器互不抢占；**AW9523B(0x58) 已删除**，器件数 3 → 2 |
| SMBus 用硬件 I2C1 | 不再 GPIO 模拟 | bit-bang 会被 LVGL 一帧 9 ms 的连续占用打断，导致 CH637 判总线超时 |
| 显示用硬件横屏 | `lcd_init_xy.inc` + 560×170 | 省掉整屏软件转置；触摸 IC 原生 560×170 |
| 过流保护（V1.7 两层 + 只读观测） | L1 CH217A 自主恒流限流/过温/自恢复 → L2 `FLAG#` 开漏线与到 CH637W `OVCUR1#/2#` 上报主机 → **无 L3 软件断电** | `EN#` 由 `PWREN1#/2#` 组级直驱；ESP32 只读 INA3221 并用 `current_anomaly.h` 推断「疑似限流」，不触发任何动作 |
| 只读异常推断 | `anomaly_eval()`：电流贴近 1.5A 且相对 VBUS 压降 ≥150mV，连续 3 次置位、连续 3 次正常清除 | 只输出 `anomaly_mask` 给 UI/`state.anom`，不是 `FLAG#` 硬证据，不代表端口已断电；`host/test_current_anomaly.c` 28 项断言全通过 |
| 采集与 UI 解耦 | 采集任务只写 `bsp_state_t` 快照 | UI 绝不直接碰总线，避免渲染被总线阻塞 |

## 3. 编译

```bash
# 1) 激活 IDF v6.0（按你的安装路径）
export IDF_TOOLS_PATH=/d/ESP/Tools/Espressif
. /d/ESP/ESP_IDF/v6.0/export.sh

# 2) 编译
cd firmware/hub
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Windows（PowerShell，本机实测路径）：

```powershell
$env:IDF_TOOLS_PATH="D:\ESP\Tools\Espressif"
$env:IDF_PYTHON_ENV_PATH="D:\ESP\Tools\Espressif\python_env\idf6.0_py3.11_env"
. "D:\ESP\ESP_IDF\v6.0\export.ps1" 2>$null | Out-Null
& "D:\ESP\Tools\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe" `
  "D:\ESP\ESP_IDF\v6.0\tools\idf.py" -C "<项目路径>\firmware\hub" build
```

> **改过 `components/bsp/Kconfig` 后必须执行一次 `idf.py reconfigure`**，
> 否则新增的 `CONFIG_BSP_MON_*` 不会进 `build/config/sdkconfig.h`，
> 驱动会静默走兜底默认值。
>
> **V1.7 最终编译**：`idf.py reconfigure` + `idf.py build` 通过，`usbhub.bin` = `0xf9e30` = **1,023,536 B**。
>
> **2026-12-10 当前状态**：分区表改为 **6MB × 2 OTA + 3.875MB storage**；12px 全量中文字库
> + 14/16/20/24px fallback 到 12px 后，`usbhub_demo.bin` = **2,988,896 B（0x2d9b80）**，
> 6MB 槽 **52% free**。详见 `docs/分区表与字体重构-2026-12-10.md`。
> 真机 UI 改版与自动化：`docs/UI手指友好改版-2026-12-10.md`、
> `docs/自动化测试通道-2026-12-10.md`。

### 打开显示功能

默认 `CONFIG_BSP_ENABLE_DISPLAY=n`（避免首次编译就要联网拉组件）。要开屏：

1. 取消 `components/bsp/idf_component.yml` 里 `espressif/esp_lcd_axs15231b` 两行注释；
2. `idf.py menuconfig` → BSP config → Enable AXS15231E display；
3. 重新 build（首次会从组件仓库拉驱动，约 30 秒）。

### 串口调试/自动化（COM3 / UART0）

固件把 UART0 也接成了 NDJSON 调试通道（demo 板没有可枚举的 USB CDC）：

```powershell
python tools\shot.py state
python tools\shot.py shot 1 tmp\shot.png
python tools\shot.py tap_text 显示与亮度
python tools\ui_auto_test.py --no-shot
```

命令：`state / hits / tap / tap_text / hold / swipe / shot / touch off`。
截图走 `SHOTB..SHOTE` 纯文本，921600 下一帧约 4 秒。完整说明见
`docs/自动化测试通道-2026-12-10.md`。

### 上位机 GUI 与天气凭据

`host/usbhub_gui.py`（Tk + 托盘）可通过 `cfg` 帧设置 WiFi、开机 MAC、
apihz 天气 ID/Key：

```json
{"t":"cfg","id":"...","ssid":"Home-5G","pass":"...","mac":"AA:BB:CC:DD:EE:FF"}
{"t":"cfg","id":"...","wid":"12345678","wkey":"abcdefghijklmnopqrst"}
{"t":"cfg","id":"...","wclear":true}
```

设备回 `cfg_ack` / `hello_ack.cfg` 只带**脱敏**的 `wid/wkey`，不回 Key 原文。
天气凭据层已拆到 `components/wcfg`（hostlink 与 weather 都依赖它，避免循环）。
详见 `docs/上位机GUI-2026-12-10.md`、`docs/上位机协议规范.md` §4.5/§4.6。

### 字库（14/16/20/24px 的 fallback）

`font_12` / `fontb_12` 是 GB2312 全量字库；其余字号按静态文案裁剪，并挂了
12px fallback（`sim/patch_font_fallback.py` 注入 `.fallback = &font_12`）。
生僻字会略小地退回 12px，而不是方框。**不要手工删掉 `.fallback`**。
改文案后跑：

```powershell
cd sim; python extract_symbols.py; python make-fonts.py
# 生成受影响的字号后，把 sim/fonts/*.c 同步到
# firmware/hub/components/ui/fonts/，再跑：
python patch_font_fallback.py
cd ..; python tools\check_glyphs.py
```

### 采样参数（menuconfig → BSP config → INA3221 monitor）

| 项 | 默认 | 说明 |
| --- | --- | --- |
| `BSP_MON_SHUNT_MOHM` | 10 | 必须与实物分流电阻一致 |
| `BSP_MON_AVG` | 1 (=4 次) | EVT 若发现长走线噪声大就调高 |
| `BSP_MON_VSHCT` / `VBUSCT` | 3 (=588 µs) | 配置寄存器 `0x00 = 0x72DF` |
| `BSP_MON_ZERO_CAL` | y | 空载零点标定，8 次平均 |
| `BSP_MON_ALERT_LIMITS` | n | 写 0x07~0x0C 限幅寄存器；本板 ALERT 引脚未接 MCU，故默认关 |

## 4. 引脚表（V0.1，待与原理图核对）

| 功能 | 信号 | GPIO |
| --- | --- | --- |
| 显示 | SCLK / D0 / D1 / D2 / D3 | 12 / 11 / 13 / 14 / 10 |
| 显示 | CS / RST / TE / BL | 9 / 8 / 7 / 6 |
| 触摸 | SDA / SCL / INT / RST | 4 / 5 / 15 / 16 |
| 采样 | SDA / SCL（**V1.7 无 AW9523B INT**） | 17 / 18 |
| CH637 | SMBCLK / SMBDAT | 39 / 38 |
| USB | D- / D+（固定） | 19 / 20 |
| 预留 | 上行 VBUS 检测 / CH637 复位 | 1 / 21 |

> 未使用：GPIO0/3/45/46（strapping）、GPIO33~37（Octal PSRAM 占用）、**GPIO2（原 `BSP_EXP_INT` / AW9523B 中断，V1.7 释放）**。
> INA3221 #0 的 A0 接 GND（0x40），#1 的 A0 接 VDD（0x41）；
> **不要把 A0 接 SCL/SDA**，那两种地址组合抗噪差，不适合量产。

## 5. 上板验证顺序（对应 VP 表）

1. **只上电不插主机**：日志应出现两片 `INA3221 @0x40/0x41 就绪 MFG 0x5449 / DIE 0x3220 / CFG 0x72DF`，以及零点标定的有效样本数；**V1.7 注意**：`EN#` 由 CH637W `PWREN#` 决定，启动时端口可能已带电，日志里带载通道会被跳过零点平均，电流未必≈0（这正是 `ZERO_CAL_IDLE_MAX_MA` 的预期行为）；
2. `bsp_hub_init` 日志出现「CH637 应答正常」→ SMBus 通了；
3. 插 U 盘到 1# 口 → 状态出现 `5G`/`480M`，电流上升；
4. 电子负载拉 2A → 电流读数误差 ≤2%（不对先查 `CONFIG_BSP_MON_SHUNT_MOHM` 与零点标定，INA3221 无 CAL 可调）；
5. 拉过流 → CH217A 自主恒流限流（约 1.5A）并可过温关断/自恢复，`FLAG#` 经 `OVCUR#` 上报主机（主机弹「USB 端口电涌」）；设备侧 `anomaly_mask` 对应位在连续 3 次采到「电流贴近限流点 + 相对 VBUS 压降」后置 1，**只是只读提示，端口不断电、不重试**；
6. 开 `CONFIG_BSP_ENABLE_DISPLAY` → 屏亮、560×170 方向正确。

## 6. 已知未完成

- 真机 `components/ui/`：把 `sim/main.c` 的页面按「进页创建、离页销毁」移植，性能页接 `hostlink_state()`，P4 长按调 `wol_send_async()`
- SNTP + 本地计时兜底、天气客户端、mDNS
- 真机 USB CDC 收发包实测（SOF 在线判据、6 s 心跳离线、`cfg`/`cmd` ACK 时序）
- 累计电量 NVS 持久化（规格要求每 5 分钟写）
- EVT 板验证：INA3221 长走线噪声 floor、地址可靠性、零点标定与告警限幅寄存器实际行为
- **V1.7 EVT 新增**：`PWREN#` 在上电 / 复位 / 上行断开三种场景的默认态；主机断开后下游口是否失电；7#（ESP32-S3 USB CDC）与 4#~6# 同属 `PWREN2#` 组、主机关该组会连带 CDC 中断（建议 7# `EN#` 常使能或 7# 不接 VBUS）；启动时端口已带电情况下零点标定的有效性
- CH637W SMBus 状态/速率寄存器解析实测
- HTTPS manifest 真实域名/证书、USB 线刷兜底工具
