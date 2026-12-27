# USBHub 6P HUB 固件

当前版本：**0.9.58**（ESP-IDF 6.0 / ESP32-S3 N16R8，16MB Flash + 8MB Octal PSRAM）。

USBHub 6P 是一块 USB3.0 六口智能扩展坞：本固件负责端口状态与电参数采集、LVGL 触摸屏界面、Wi-Fi 配网/联网、WOL、OTA 升级，以及与 Windows 上位机 **USBHub Desktop** 的 USB 通信。

## 硬件

- **主控**：ESP32-S3（Wi-Fi + USB Host）
- **USB3 HUB 芯片**：**CH637X**（SMBus/I2C1，100kHz；读取六口连接状态与协商速率）
- **电流/电压**：INA3221 × 2（6 个用户口 A1~A5、C6）
- **屏幕**：**YDP302BT003-V1A**，3.02 英寸 170×560 触摸横屏，AXS15231E，QSPI 40MHz
  - 厂商版本页：<https://github.com/osptek/display-tft-3.02inch-170x560/tree/main/versions/YDP302BT003-V1A>
- **端口供电保护**：CH217A 硬件限流/过温保护由 CH637X 的 PWREN 组级控制；ESP32 不直接控制端口电源，只读采集电压/电流并给出「疑似限流」推断位（`anomaly_mask`）。
- **数据接口**：ESP32-S3 USB（CDC NDJSON 上位机链路 + HID 调试/刷屏接口）。

## 功能

- **端口页**：A1~A5、C6 六口实时速率、电压、电流、功率、连接/仅供电/空闲状态。
- **波形页**：最近 12 秒（60 个原始点）的电流/电压/速率曲线，2px 线宽、自动量程、30fps 自适应插值平移；固件采样历史 24 秒。
- **性能页**：电脑 CPU/GPU/内存/网速与 ESP32 运行状态（电脑指标由上位机推送）。
- **DeepSeek / 鲸鱼页**：DeepSeek API 余额、DSH 工作状态胶囊、鲸鱼动画与按压反馈。
- **可选页面**：远程开机 WOL、待机/天气、音乐歌词、设置等；页面显示由设备配置控制，隐藏页面可跳过。
- **触摸交互**：拖动/惯性翻页、首尾页橡皮筋回弹、防重复点击；HTTP 手机配网页与 HUB 触摸配网。
- **自动化相关**：HUB 端支持电脑开机/关机自动翻页与 WOL 远程开关机；上位机端的程序/USB 插入规则见主 README。
- **联网**：WiFi STA + NVS 凭据 + SoftAP 手机配网页面（`USBHub-xxxx` 热点）；WiFi/天气/时间同步。
- **OTA**：检查 GitHub `hub/release/manifest.json`，HTTPS 下载到备用 OTA 分区并回滚确认；上位机也可通过 HID 上传固件到未运行分区。
- **OTA 回退**：如果 HUB 的 Wi-Fi 网络无法直连 GitHub，手动检查会快速提示无法连接；USBHub Desktop 在线时，HUB 会同时请电脑代取正式 `hub/release/manifest.json` 并经 USB 回传，因此仍可在 HUB 屏幕上看到“已是最新/有新版本”。电脑网络也不可达时请用电脑端“设备配置 → 固件升级”。
- **自动检查**：开机联网后约 5 分钟首次检查，之后每 24 小时自动检查一次（只检查，不自动安装）；已是最新页也有“重新检查”按钮，无需断电重启。USBHub Desktop 在线时自动检查同样会通过电脑转发 manifest。

## 组件结构

| 组件 | 作用 |
|---|---|
| `components/bsp/` | 板级初始化、引脚、CH637X SMBus、INA3221 采样、显示/触摸驱动、只读异常推断 |
| `components/ui/` | LVGL 页面、状态胶囊、鲸鱼/波形/性能/WOL/设置、触摸手势与快照缓存 |
| `components/hostlink/` | USB CDC 上的 NDJSON 双向协议（`hello` / `state` / `cfg` / `ctl` / `cmd` / OTA 分块 / HID 调试） |
| `components/netwifi/` | Wi-Fi STA、NVS 凭据、SoftAP + HTTP 手机配网页面 |
| `components/wcfg/` | 片上配置/页面显隐、显示与交互设置（NVS） |
| `components/wol/` | Wake-on-LAN 魔术包与网络唤醒 |
| `components/ota/` | manifest 检查、HTTPS OTA、通道 URL 拼装、回滚确认 |
| `components/timesync/` | SNTP 校时与 HTTPS Date 回退 |
| `components/weather/` | 天气数据客户端 |
| `components/dsh_status/` | DSH Host 状态 UDP 19821 接收与 6 秒离线判定 |

## 上位机通信

- **USB CDC NDJSON**：一行一条 JSON。HUB 周期发送 `state`（`state_ms` 可由上位机 `cfg` 配置，200–2000ms，对应 5Hz 上限）；上位机下发 `cfg`、`ctl`（翻页/动作）、`cmd`、OTA 分块等。
- **OTA 检查回退**：HUB 手动检查时若上位机在线，会发送 `cmd op=ota_check_host`；电脑从 `raw.githubusercontent.com` 取正式 HUB manifest 后发送 `{"t":"ota_manifest","version":...}`。
- **HID 接口**：真机调试、截屏、触摸注入、固件下载和 `dbg` 调试命令；量产/发布不依赖 HID 工具。
- **DSH 状态**：仓库 `plugins/dsh-hub-status/` 通过局域网 UDP 19821 广播 `dsh_status`；HUB 在 6 秒无心跳后显示 DSH 离线。
- **协议真值**：以 `components/hostlink/include/hostlink.h` 与 `components/ui/` 实现为准。

## 构建与烧录

在 ESP-IDF 6.0 环境中（Windows/Linux 均可）：

```bash
cd firmware/hub
idf.py set-target esp32s3
idf.py -B build_hub_fixed build
# 产物：build_hub_fixed/usbhub.bin
```

- 分区表：`partitions.csv`（双 OTA 分区）；默认配置 `sdkconfig.defaults` 为 N16R8 / Octal PSRAM / 16MB Flash。
- `sdkconfig` 已配置 OTA 基础地址：`https://raw.githubusercontent.com/ztstc/USB3Hub-6P/main`；正式 HUB 通道为 `hub/release/manifest.json`。
- 首次线刷需要写入 bootloader、partition-table、ota_data 与 `usbhub.bin`；部分区域位于 0xF000..0x11000，线刷后请按 ESP-IDF 分区偏移完整烧录。日常升级使用上位机固件 OTA 或 OTA 通道。
- 发布新固件时，把 `usbhub.bin` 放到仓库 `hub/release/usbhub.bin`，并同步 `hub/release/manifest.json` 的 `version`、`url`、`size`、`notes`。

## 0.9.58 版本要点

- WOL/远程开关机页长按：**墙钟计时 3 秒**；LVGL 的 RELEASED/PRESS_LOST 不再直接取消，按住期间允许较大范围移动（半径 110px），短时触点丢失最多宽限 **350ms** 并继续累计；长按期间暂停全局翻页手势，避免页面被滑走导致定时器销毁。持续松手或持续移出容错区约 350ms 才取消。满 3 秒后电脑在线路径立即请求上位机关机（不再额外延迟 3 秒）；离线路径立即发送 WOL 魔术包，之后是电脑自身开机耗时。
- 波形页保持原始点、2px 曲线与自适应 30fps 插值平移，修复周期性卡顿和刻度标签闪烁。
- DSH 工作中状态使用文字波浪高亮；余额页/鲸鱼页合并为单个状态胶囊，修复胶囊透明度溢出。
- 触摸：松手坐标保持、3 帧 release 防抖、8px 拖动死区、速度惯性翻页与首尾页橡皮筋回弹。
- 显示：AXS15231E QSPI 40MHz、LVGL DIRECT 双整屏 PSRAM、40 行 band 双缓冲 DMA。

## 相关仓库内容

- 上位机源码：`desktop/`（Windows，Rust core + 系统 WebView2；产品名 USBHub Desktop 2.0.2）
- DSH 状态插件：`plugins/dsh-hub-status/`
- OTA 固件与清单：`hub/release/`
- 硬件资料、实拍和屏幕资料：仓库根 `README.md` 与 `hardware/README.md`
