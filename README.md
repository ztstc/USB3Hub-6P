# USBHub 6P — USB3.0 六口智能 HUB

一套完整的 USB3.0 六口智能扩展坞项目：**ESP32-S3 HUB 固件 + Windows 上位机 + 硬件交付物 + 协议/测试文档**。

> 当前源码版本：**固件 0.9.58 / 上位机 2.0.2**  
> 主要硬件：ESP32-S3 + CH637W USB3 HUB + INA3221×2（6 路电压/电流/功率）+ AXS15231E 560×170 触摸横屏。

## 项目亮点

- **真机 HUB 屏幕**：端口实时状态、电压/电流/上传下载波形、性能页、远程开机（WOL）、DeepSeek 余额、DSH 工作状态、音乐歌词/频谱等可选页面；支持触摸拖动、速度惯性翻页、首尾页橡皮筋回弹与重复点击防误翻页。
- **Windows 上位机（Rust + 系统 WebView2）**：六口实时监控、趋势图、CSV 数据录制、WiFi/天气/显示设置、自动化任务、固件 OTA、壁纸上传、开机自启动等。这是唯一在用的客户端，不再保留旧 Electron/Python 版本。
- **DSH 工作状态联动**：局域网 UDP 心跳把 DSH 工作中状态同步到 HUB；余额页/鲸鱼页用单个合并状态胶囊展示 API 与 DSH 状态，工作中使用**文字波浪高亮**（只高亮文字，不改胶囊底色）。
- **自动化任务**：电脑开机/关机（HUB 端执行）、程序运行、程序停止运行、HUB 有 USB 设备插入（数据设备 / 仅供电 / 数据或供电，上位机端执行）；满足条件延时后自动切换 HUB 主页面。
- **可调波形刷新率**：上位机监控页支持 0.5 / 1 / 2 / 5 Hz 实时状态与趋势刷新；5Hz 对应固件电压/电流 5Hz 采集上限。
- **可维护的测试**：ESP-IDF 固件、Rust 单元测试、Windows 客户端 WebView2 冒烟测试、HID 交互性能回归、DSH 心跳协议测试。

## 1. HUB 屏幕主要页面

真机 0.9.58 HID 帧缓冲截屏（560×170）：

| 端口页 | 波形页 |
|---|---|
| ![HUB 端口页](docs/images/readme/hub-page1.png) | ![HUB 波形页](docs/images/readme/hub-page2.png) |
| **性能页** | **DeepSeek 鲸鱼页（含 DSH 状态胶囊）** |
| ![HUB 性能页](docs/images/readme/hub-page3.png) | ![HUB 鲸鱼页](docs/images/readme/hub-page8.png) |

- **端口页**：6 个端口（A1~A5、C6）实时速率、电压、电流、功率与连接/仅供电/空闲状态
- **波形页**：电流/电压/速率趋势，2px 曲线、量程自动切换、30fps 插值平移
- **性能页**：ESP32 内存、刷屏耗时、上位机 CPU/GPU 等运行状态
- **鲸鱼 / DeepSeek 页**：余额、状态胶囊、鲸鱼按压与刷新；DSH 工作中文字波浪高亮

> 更多历史页面（远程开机 WOL、DeepSeek 经典余额页、待机时间/天气、音乐歌词/频谱、设置等）见 `docs/` 记录；鲸鱼页素材声明见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 2. 上位机主要页面

Windows 客户端 **USBHub Desktop 2.0.2**：

### 实时监控 / 端口趋势

![上位机实时监控](docs/images/readme/desktop-monitor.png)

### 自动化任务

![上位机自动化任务配置](docs/images/readme/desktop-automation.png)

> 监控页还包含数据录制（CSV）、WiFi/天气/页面显示/壁纸设置、固件 OTA、自动更新检查；自动化支持电脑开关机、程序运行/停止、HUB 有 USB 设备插入（数据/仅供电/任一）。

## 3. 实物拍摄

作者实拍的 **第一代样机**，已压缩后放入 [`docs/images/hardware/`](docs/images/hardware/)：

| 正面 | 连接 USB 设备 |
|---|---|
| ![实物正面](docs/images/hardware/hardware-front.jpg) | ![连接设备正面](docs/images/hardware/hardware-connected.jpg) |
| **侧面左（USB-A 口）** | **侧面右** |
| ![侧面左](docs/images/hardware/hardware-left.jpg) | ![侧面右](docs/images/hardware/hardware-right.jpg) |
| **背面（Type-C 供电/上行）** | **拆解（ESP32-S3 主板 + 屏幕）** |
| ![背面](docs/images/hardware/hardware-back.jpg) | ![拆解](docs/images/hardware/hardware-teardown.jpg) |

## 4. 配网页面

HUB 开启 **手机配网** 后，手机连接设备热点（`USBHub-xxxx`），自动弹出或打开配网页：

![手机配网页面](docs/images/readme/provisioning-portal.png)

流程：手机连上 HUB 配网热点 → 在页面选择或手动输入 WiFi SSID → 输入密码（开放网络留空）→ 可选填写电脑开机 MAC → 点“保存并连接” → HUB 切回 STA 模式并关闭配网热点。页面右上角显示设备热点名，支持重新扫描网络。

## 5. 产品架构

```mermaid
flowchart TB
    subgraph PC["Windows 上位机：USBHub Desktop"]
        UI["WebView2 界面<br/>实时监控 / 趋势图 / 自动化 / 设置"]
        CORE["Rust core<br/>HID 通信 / metrics / 自动化调度 / 更新检查"]
        DSH["DSH Host 插件<br/>dsh-hub-status"]
        REC["CSV 数据录制"]
        UI <--> CORE
        CORE --> REC
        DSH -. "局域网 UDP 19821 心跳" .-> HUBMCU
    end

    subgraph HUB["USBHub 6P 智能 HUB"]
        HUBMCU["ESP32-S3<br/>Wi-Fi + USB Host + OTA + 双核任务"]
        LCD["LVGL UI<br/>AXS15231E 560×170 触摸横屏"]
        HUBIC["CH637W USB3 HUB<br/>A1~A5 + C6 六口"]
        INA["INA3221 ×2<br/>6 路电压/电流/功率采样 5Hz"]
        POWER["5V 供电 / Type-C 上行 / 保护电路"]
        HUBMCU <--> LCD
        HUBMCU <-->|"SMBus / I2C"| HUBIC
        HUBMCU <-->|"I2C 采样"| INA
        HUBIC --> POWER
    end

    CORE <-->|"USB HID / CDC NDJSON<br/>hello / state / cfg / ctl / cmd / OTA"| HUBMCU
    USB["USB 外设<br/>键盘/鼠标/U盘/硬盘盒..."] --> HUBIC
    CLOUD["DeepSeek API / 天气服务 / GitHub"] -. "HTTPS（Wi-Fi）" .-> HUBMCU
    HUBMCU <-->|"余额/天气/OTA 检查"| CLOUD
```

数据链路：

1. **HUB 端**：CH637W 提供 USB 设备连接状态与速率；INA3221 采集 6 路电压/电流/功率（5Hz）；ESP32-S3 汇总为状态快照并刷新 LVGL 页面，同时通过 USB HID/CDC 向 Windows 上位机发送 `state`。
2. **上位机端**：Rust core 接收 HID/CDC 数据 → 驱动 WebView2 实时卡片、趋势图、自动化规则和 CSV 录制；通过 `cfg`/`ctl`/`cmd` 下发设置、页面切换和远程关机请求。
3. **扩展链路**：DSH Host 插件经局域网 UDP 19821 向 HUB 推送工作状态；HUB 通过 Wi-Fi HTTPS 查询 DeepSeek 余额、天气和时间，并从 GitHub 仓库检查/下载 OTA 更新。
4. **发布链路**：上位机与 HUB 的更新检查统一指向 GitHub 仓库 [`ztstc/USB3Hub-6P`](https://github.com/ztstc/USB3Hub-6P)：上位机走 Releases / `desktop/release/manifest.json`；HUB 固件走 `hub/release/manifest.json`；演示板走 `demo/release/manifest.json`。

## 6. 硬件版本与交付物

**当前照片和 PCB 预览均为第一代样机；第二代硬件仍在打样中。**

| 第一代 PCB 正面预览 | 第一代 PCB 背面预览（含角色图案） |
|---|---|
| ![第一代 PCB 正面](docs/images/hardware/pcb-gen1-front.png) | ![第一代 PCB 背面](docs/images/hardware/pcb-gen1-back.png) |

- 第二代设计 Gerber（**打样中，尚未量产**）：[hardware/gerber制造文件/2026-12-25第二代.zip](hardware/gerber制造文件/2026-12-25第二代.zip)
- 第二代 BOM（设计版）：[hardware/BOM_2026-12-26第二代.xlsx](hardware/BOM_2026-12-26第二代.xlsx)
- 补充说明：[hardware/README.md](hardware/README.md)

PCB 背面含出处不明的角色图案，已按同一权利声明处理，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

## 仓库结构

```text
.
├─ firmware/hub/              ESP32-S3 HUB 固件源码（ESP-IDF 6 / ESP32-S3 N16R8）
├─ desktop/                   Windows 上位机源码（Rust core + HTML/CSS/JS + WebView2）
├─ hardware/                  硬件交付物：第一代预览、第二代设计 Gerber、第二代 BOM
├─ plugins/dsh-hub-status/    DSH Host 状态心跳插件（UDP 19821）
├─ sim/                       LVGL 桌面仿真器源码
├─ tools/                     真机 HID 烧录/截屏/性能测量/OTA 发布等脚本
├─ tests/                     协议测试、交互回归、假 DSH 状态发送器
├─ docs/                      设计、协议、硬件审查、性能优化与测试记录
│  ├─ images/readme/          README 截图
│  └─ images/hardware/        第一代实拍照片与 PCB 预览
├─ hub/release/               HUB 固件 OTA manifest + 0.9.58 固件包
├─ demo/release/              演示板 OTA manifest + 固件包
├─ desktop/release/           Windows 客户端更新清单
├─ out/                       本地发布产物（不纳入 Git；发布请走 GitHub Releases）
└─ backup/  archive/  tmp/    本地历史/归档/临时文件（不纳入 Git）
```

### 不包含在本仓库中的内容

- 第三方芯片数据手册（`hardware/datasheets/`）、屏幕供应方 `display-tft-*` demo：版权不属于本项目。
- 原理图网表（`hardware/netlists/`）：按要求不直接上传。
- 外壳 CAD 原档（`hardware/外壳/`）以及已停用的历史客户端代码（仅作者本地 archive 留档，不公开、不再维护）。
- 构建缓存、编译产物、exe/bin、本地固件历史备份、日志与截图临时文件：由 `.gitignore` 排除。

## 构建

### 固件（ESP-IDF 6，目标 ESP32-S3）

需要本机安装 ESP-IDF 6.0 及 ESP32-S3 工具链，并在 ESP-IDF 环境中执行：

```powershell
cd firmware\hub
idf.py -B build_hub_fixed build
# 产物：build_hub_fixed\usbhub.bin
```

工程配置为 ESP32-S3 N16R8（16MB Flash / 8MB Octal PSRAM），屏幕 QSPI 40MHz，双 OTA 分区。首次烧录分区/引导见 `docs/OTA升级方案.md` 及 `tools/hid_flash.py`。

### 上位机（Windows）

需要 Node.js、Rust、WebView2 Runtime：

```powershell
cd desktop
npm install
npx tauri build --no-bundle
# 产物：src-tauri\target\release\usbhub-desktop.exe
# 发布时命名为：USBHub-Desktop-2.0.2.exe
```

### 测试

```powershell
# Rust 单元测试（含自动化的 USB 数据/仅供电/任意分类）
cd desktop\src-tauri
cargo test --release

# Windows 客户端全量冒烟（会临时启动应用、要求 HUB 已连接）
cd ..\..
node desktop\tests\smoke-rust-core.mjs

# 真机 HID 交互回归（无上位机占用 HID 时）
python tests\ui_interaction_regression.py
```

## 上位机自动化条件

自动化任务可在 `设备配置 → 自动化任务` 配置：

| 触发条件 | 说明 |
|---|---|
| 电脑开机 / 电脑关机 | 由 HUB 固件执行（独立开关机自动翻页） |
| 程序运行 | 上位机检测到指定进程首次出现 |
| 程序停止运行 | 先观察到程序运行，随后退出时触发 |
| HUB 有 USB 设备插入 | 条件可选：数据设备 / 仅供电 / 数据或供电 |

USB 判定：端口协商到速率（1.5M/12M/480M/5G）为数据设备；无数据协商但电流 >0.05A 为仅供电；任一满足为数据或供电。全部规则支持延时（秒）、目标页面、启用/停用及隐藏页校验。

## 波形与刷新率

- HUB 屏幕波形页：5Hz 原始历史采集（24秒环形缓冲）；显示最近 60 个原始点（12秒），保持原始形状、2px 线宽；chart 位置按新历史到达触发自适应30fps插值，避免周期性停顿。
- 上位机“端口趋势”：刷新率可选 0.5 / 1 / 2 / 5 Hz，通过 `cfg.state_ms`（200..2000ms）同步给 HUB，并保存到 NVS；上位机最多保留 120 条趋势点。
- **电压/电流最高有效采样率为 5Hz**（INA3221 采集通道节拍）；USB 速率寄存器固件按20Hz轮询，但当前随统一状态包发送（最高5Hz档）。
- 截图中的波形/数值来自实际接入设备；`docs/屏幕交互性能优化-2026-12-26.md` 记录了各轮性能数据与失败回退。

## 仓库与发布

本仓库：**<https://github.com/ztstc/USB3Hub-6P>**

- 主仓库根目录即项目根目录；`main` 为公开分支，旧开发历史/备份分支只保留在作者本地。
- 原 `hub-ota` 的 OTA 发布历史已合并到本仓库：`hub/release/`（HUB 固件）、`demo/release/`（演示板）、`desktop/release/`（Windows 客户端更新清单）。
- 更新检查地址已统一指向 `ztstc/USB3Hub-6P`：
  - 上位机：GitHub Releases / `desktop/release/manifest.json`（`desktop/src-tauri/src/core_backend.rs` 的 `UPDATE_REPO`）
  - HUB 固件：`https://raw.githubusercontent.com/ztstc/USB3Hub-6P/main/hub/release/manifest.json`
  - 演示板：`https://raw.githubusercontent.com/ztstc/USB3Hub-6P/main/demo/release/manifest.json`
  - 时间同步的 HTTPS Date 回退也指向新仓库的 demo manifest
- 发布新版本时：把构建产物上传到对应路径或 GitHub Releases，并更新对应 manifest 的 version/url/size/notes。

## 许可与素材声明

本仓库的代码与文档采用 [MIT License](LICENSE)。

鲸鱼图像等素材的许可/来源说明见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，其中包含权利声明全文。

> 如果你认为 ztstc/USB3Hub-6P/ 中有素材侵犯了你的权利，请在本仓库开一条 issue，说明文件名与依据，我们会在核实后立即替换或移除，不附加其它条件。我们也欢迎直接提供可自由再分发的替代素材。

## 文档索引

更多设计、协议、硬件和测试记录见 [`docs/README.md`](docs/README.md)。
