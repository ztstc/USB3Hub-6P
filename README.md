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

## 截图

### HUB 屏幕（0.9.58，真机 HID 帧缓冲截屏）

| 端口页 | 波形页 |
|---|---|
| ![HUB 端口页](docs/images/readme/hub-page1.png) | ![HUB 波形页](docs/images/readme/hub-page2.png) |
| **性能页** | **DeepSeek 鲸鱼页（含 DSH 状态胶囊）** |
| ![HUB 性能页](docs/images/readme/hub-page3.png) | ![HUB 鲸鱼页](docs/images/readme/hub-page8.png) |

> 鲸鱼页包含来源不明的鲸鱼图像素材，不在 MIT 许可范围内；详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

### Windows 上位机（2.0.2）

![上位机实时监控](docs/images/readme/desktop-monitor.png)

![上位机自动化任务配置](docs/images/readme/desktop-automation.png)

### 硬件预览 / 实物图

![USBHub 6P V2 PCB 正面渲染](docs/images/hardware/pcb-v2-front.png)

实物拍摄照片由作者补充到 [`docs/images/hardware/`](docs/images/hardware/README.md) 后会在本节展示。
（PCB 背面含权利出处未确认的角色图案，因此背面预览与 Gerber 暂未公开上传，详见 [hardware/README.md](hardware/README.md) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。）

## 仓库结构

```text
.
├─ firmware/hub/              ESP32-S3 HUB 固件源码（ESP-IDF 6 / ESP32-S3 N16R8）
├─ desktop/                   Windows 上位机源码（Rust core + HTML/CSS/JS + WebView2）
├─ hardware/                  本项目硬件交付物说明（BOM；Gerber 暂本地保存）
├─ plugins/dsh-hub-status/    DSH Host 状态心跳插件（UDP 19821）
├─ sim/                       LVGL 桌面仿真器源码
├─ tools/                     真机 HID 烧录/截屏/性能测量/OTA 发布等脚本
├─ tests/                     协议测试、交互回归、假 DSH 状态发送器
├─ docs/                      设计、协议、硬件审查、性能优化与测试记录
│  ├─ images/readme/          README 截图
│  └─ images/hardware/        作者补充的实物照片（待上传）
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

## 仓库命名 / 发布

推荐 GitHub 仓库名：**`usbhub-6p`**（`ztstc/usbhub-6p`）。

- 可把原 `ztstc/usbhub-ota` 重命名/迁移为 `usbhub-6p`，保留其 GitHub Releases 作为固件/上位机发布通道；已发布版本的更新地址目前仍指向 `ztstc/usbhub-ota`，改名后需要同步更新 `desktop/src-tauri/src/core_backend.rs` 的更新检查地址与更新兼容策略。
- 本仓库根目录就是 Git 主仓库根目录；只公开本仓库的 `main` 分支，不要把本地历史备份分支/旧归档一起推送。

## 许可与素材声明

本仓库的代码与文档采用 [MIT License](LICENSE)。

鲸鱼图像等素材的许可/来源说明见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，其中包含权利声明全文。

> 如果你认为 ztstc/usbhub-6p/ 中有素材侵犯了你的权利，请在本仓库开一条 issue，说明文件名与依据，我们会在核实后立即替换或移除，不附加其它条件。我们也欢迎直接提供可自由再分发的替代素材。

## 文档索引

更多设计、协议、硬件和测试记录见 [`docs/README.md`](docs/README.md)。
