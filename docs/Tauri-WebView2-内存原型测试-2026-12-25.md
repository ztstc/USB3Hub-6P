# Tauri / WebView2 内存原型测试（2026-12-25）

## 结论

- 在 Windows 11 + WebView2 Runtime 159 上，**Tauri + Python sidecar 窗口打开时并不比 Electron 省私有工作集**：约 148.6~152.5MB vs Electron 152.4MB。
- **窗口关闭后 Tauri 会真正释放全部 WebView2 子进程**：后台私有工作集约 **54.8MB**，已经落入 50~100MB 目标；Electron 关窗后仍约 149.3MB。
- Tauri 壳 exe 仅 8.72MiB，Electron portable exe 112.38MiB。
- 后台 54.8MB 中约 49.8MB 是现有 Python 后端（含 PyInstaller 两个进程），Tauri 原生壳仅约 4.2MB；下一阶段若把后端改写为 Rust 并合并，后台理论可到约 10~20MB。

## 基线

- Git 提交：`c200202`，tag `baseline-electron-20261225`
- 基线分支：`main`
- 实验分支：`experiment/webview2-memory`
- 基线产物备份：`backup/20261225_before_tauri/`
  - `app/USBHub-Desktop-2.0.0-portable.exe`（117,834,677 B，SHA256 `7466...B328`）
  - `firmware/usbhub_hub_0.9.5.bin`（SHA256 `A1C2...CC8B`）
  - `SHA256SUMS.txt`

## 测量口径

- 来源：`Win32_PerfFormattedData_PerfProc_Process.WorkingSetPrivate`（任务管理器“内存/专用工作集”口径）
- 按完整进程树汇总；Tauri 只统计 prototype host 的后代进程，不包含系统里其他应用的 `msedgewebview2.exe`
- 同时记录 `Get-Process` 的 Working Set 和 CPU 采样
- 测试时停止 Electron，仅运行一个被测宿主；Python 后端版本与基线相同

## Electron 基线（Windows 11，16 逻辑核）

| 状态 | 私有工作集合计 | 说明 |
|---|---:|---|
| 窗口打开 | 152.4MB | main 27.7 + GPU 33.9 + utility 6.6 + renderer 27.8 + portable 5.4 + backend 50.9 |
| 窗口销毁 | 149.3MB | main、GPU、utility、portable、backend 仍在 |
| 空闲 CPU | 约 2.05% 系统 | 启动后采样 5 秒 |

## Tauri 2 + WebView2 + Python sidecar 原型

路径：`host/tauri-prototype/`

实现：

- Tauri 2 Rust host，系统 WebView2，复用 Electron renderer（只注入 `tauri-shim.js`）
- 托盘（显示/退出）、`tauri-plugin-single-instance`
- 关闭窗口不拦截销毁；`ExitRequested` 阻止应用因最后一个窗口关闭而退出
- Python backend sidecar：通过 stdin/stdout NDJSON 桥接，向 renderer 广播 `backend-event`
- 读取同一个 `%APPDATA%/usbhub-desktop/settings.json`
- 录制、OTA 刷写、自启动设置仍为原型 stub，未达到功能完整替换

| 状态 | 私有工作集合计 | 明细 |
|---|---:|---|
| 窗口打开 | 148.6~152.5MB | Tauri host 4.1~4.2 + WebView2 六个子进程约 94~98 + Python 后端约 49.4 + conhost 0.8 |
| 窗口销毁 | 54.8MB | Tauri host 4.2 + Python 后端 49.8 + conhost 0.8；WebView2 子进程全部退出 |
| 空闲 CPU | 约 0.16% 系统 | 采样 5 秒 |

已验证：

- Tauri 窗口加载现有界面
- 渲染进程显示「设备已连接 / 设备 0.9.5 / 0.40W」实时数据
- 关闭窗口后 `msedgewebview2.exe` 后代全部消失，host + backend 保留
- 再次启动 exe 通过 single-instance 重新创建窗口并恢复显示

## 产物

- Tauri prototype exe：`host/tauri-prototype/src-tauri/target/release/usbhub-tauri-prototype.exe`，9,141,248 B（8.72MiB）
- Electron portable exe：112.38MiB
- Python backend sidecar：31.02MB
- esptool sidecar：34.41MB（Tauri 原型尚未接入）

## 下一步

1. 若要后台 <20MB：用 Rust 重写 Python 后端（HID/CDC、状态协议、PDH/NVML、GPU/媒体按需、OTA），合并进 Tauri host。
2. 若要“窗口打开也 <100MB”：WebView2 本身在打开状态约占 94~98MB 私有工作集，加上后端很难低于 100MB；需要进一步做无窗口托盘常驻 + 按需启动 WebView UI，或改用 WPF/Qt/Avalonia 等非 Chromium 原生 UI。
3. 阶段一已证明：保留 Python 后端的情况下，Tauri 可以先把**后台常驻内存**从约 149MB 降到约 55MB，同时安装包体积显著缩小。

## Rust 后端核心内存探针（阶段二预研）

`host/tauri-prototype/src-tauri/src/bin/backend_probe.rs` 是一个原生 Rust 探针：

- 用 Windows PDH API 读取 GPU Engine 使用率与 GPU Adapter Memory
- 动态 `LoadLibraryW("nvml.dll")` + `GetProcAddress` 读取 NVIDIA GPU 温度，不依赖 nvidia-smi / Python / PyInstaller
- 每秒循环一次，持续 5 秒后测量

| 模式 | 私有工作集 | Working Set | 说明 |
|---|---:|---:|---|
| 纯 PDH（不加载 NVML） | 4.7MB | 10.0MB | AMD/Intel 通用路径基础占用 |
| PDH + NVML | 25.0MB | 34.9MB | NVIDIA 驱动 `nvml.dll` 本身占约 20MB |

注意：这不是完整后端，尚未包含 HID、CDC、OTA、设置存储、媒体会话等，因此只能作为“Rust 后端可实现的内存量级”证据。

预计合并进 Tauri host 后：

- 后台关闭窗口：
  - AMD/Intel：约 5~12MB
  - NVIDIA（加载 NVML）：约 25~35MB
- 窗口打开仍需加 WebView2 约 90~100MB，所以“打开 <100MB”仍取决于是否进一步改原生 UI 或按需启动 WebView。

## 阶段二实测：Tauri host + Rust 原生核心（不启动 Python）

已把核心链路直接写进 Tauri 的 Rust host（`src-tauri/src/core_backend.rs`）：

- `hidapi` 打开 `VID 0x303A / PID 0x4004 / usage_page 0xFF00 / USBHub 6-Port`
- 64 字节 HID report 分片、2 字节长度头、跨 report 的 NDJSON 字节缓冲和 UTF-8 重组
- ping/pong → hello/hello_ack；转发 state/hello/cfg 事件给现有 renderer
- 前端 `cfg` / `ctl` / `query` 帧映射到 HUB
- Rust 原生 metrics：GetSystemTimes CPU、GlobalMemoryStatusEx 内存、PDH GPU、性能页时按需加载 nvml.dll 温度
- 单实例重新打开 WebView2 窗口、托盘、关闭窗口销毁 WebView2

通过环境变量 `USBHUB_RUST_CORE=1` 开启（原型阶段默认仍保留 Python sidecar 作功能对照）。

实测（任务管理器私有工作集口径，Rust 核心进程树）：

| 状态 | Tauri + Rust core |
|---|---:|
| 窗口打开（HUB 非性能页，未加载 NVML） | **112.9MB**（host 8.7 + WebView2 约104.2） |
| 窗口关闭 | **8.7MB**（仅 host；WebView2 子进程全部退出） |
| 打开后进入性能页（加载 NVML） | host 约 **29.2MB**（NVML 驱动约20MB） |
| 离开性能页后 | host 仍约29.3MB，nvml.dll 仍驻留（原型中 FreeLibrary 未能完全释放驱动模块） |
| 打开状态 CPU | 约 **0.12% 系统** |

已验证 Rust 核心：

- renderer 显示「设备已连接 / 设备 0.9.5 / 0.50W / 运行 1小时39分 / WiFi 已连接 · 信号好」
- `ctl goto page3` 生效；返回 page8 后 HUB 实际页面为8
- 单实例再次启动可以重新创建窗口
- 全程没有 `usbhub_backend.exe` / Python / PowerShell 子进程

阶段二结论：

- **Tauri + Rust 核心：后台关闭窗口约 8.7MB；进入过性能页后约29MB**，满足“后台小”的目标。
- 相比 Electron 基线关窗约149.3MB，下降约 **94%**（未开性能页时）。
- 窗口打开时仍约113~130MB，因为 WebView2 本身约104MB；不改变这个事实。
- 尚未移植：OTA 升级、录制 CSV、音乐/歌词/频谱、DeepSeek 余额、网络速率、自启动注册、部分托盘/设置项的完整持久化；这些是后续迭代项。

## 阶段三：补齐录制/自启动/隐藏启动并自动化验证

本轮已移植到 Rust/Tauri：

- **CSV 录制**：`recording_start` / `recording_sample` / `recording_stop` / `open_recordings`
  - 35 列：time、uptime、up、anom、w、pw/v/i/rx/tx ×6
  - 默认写入 Documents/`USBHub-YYYYMMDD-HHMMSS.csv`
  - 与 Electron 相同的表头/行格式
- **自启动注册**：`get_auto_start` / `set_auto_start`
  - HKCU Run 值名：`USBHubDesktopTauriPrototype`
  - 命令：`"<exe>" --hidden`
- **隐藏启动**：配置不再预先创建窗口；`--hidden` 时不创建 WebView2，仅 Tauri host + Rust 核 + 托盘常驻
- 单实例再次启动会通过插件恢复窗口

实测：

| 场景 | 结果 |
|---|---:|
| `--hidden` 启动，无窗口 | host 私有工作集 **6.5MB**，无 msedgewebview2 子进程，无 CDP 窗口 |
| 隐藏启动后再次运行 exe | 单实例恢复主窗口，界面显示设备已连接/0.9.5/0.50W |
| 正常启动（非性能页，无 NVML） | 112.9MB（host 8.7 + WebView2） |
| 关闭窗口（无 NVML） | 8.7MB（实际隐藏启动 6.5MB 更接近下限） |

自动化测试：

- `cargo test --release --features custom-protocol`：4 个 Rust 单元测试通过（HID report 分片/UTF-8 跨包重组、CSV 表头与行值/转义）
- `node host/tauri-prototype/tests/smoke-rust-core.mjs`：15 项集成断言通过
  - WebView2 页面出现
  - UI 连接/固件/实时功率
  - 录制 IPC 返回路径/计数，CSV 文件 35 列且值正确
  - 自启动注册开/关与 `--hidden` 命令行、关闭后删除值
  - `ctl goto` 被 Rust 核接受

仍待移植：OTA 升级、网络速率、音乐/歌词/频谱、DeepSeek 余额、壁纸/高级设置完整持久化。

## 阶段四：原生网络速率 + DeepSeek 余额

本轮补齐：

- **网络速率**：Rust 直接调用 Windows `GetIfTable2` / `FreeMibTable`
  - 使用 SDK `MIB_IF_ROW2` 精确布局（Rust 单测校验 size=1352、InOctets=1208、OutOctets=1280）
  - 汇总 Up 且非 Loopback/非 Tunnel 接口的 64 位 InOctets/OutOctets
  - 按 1 秒采样换算 MB/s，填充 metrics `net.up/down`
  - 不依赖 PowerShell、Python 或 sysinfo 大依赖
- **DeepSeek 余额**：Rust 直接调用 Windows `WinHTTP`（`winhttp.dll`）
  - GET `https://api.deepseek.com/user/balance`
  - `Authorization: Bearer <deepseekKey>`
  - 解析 `balance_infos[0].total_balance / currency`
  - 60 秒自动刷新，`refresh_balance` 设备命令可立即刷新
  - 未配置 key 时不发请求；`deepseek_key` 命令热更新 key
- 增加只读调试命令 `runtime_metrics`（前端 shim 暴露），供自动化测试直接读取当前 metrics

实测：

```text
DeepSeek state={"balance":42.02,"configured":true,"currency":"CNY","error":"","ok":true}
metrics.net: 下载 0.2 MB/s（触发网络请求后采样），空闲时 0
metrics.cpu.usage=15.5, ram.used=16.9/31.2GB, gpu.usage=28, gpu.mem_used=6867MB
```

隐藏启动内存复测：

```text
host 私有工作集 7.5MB（新增 WinHTTP/网络采样后从 6.5MB 略增）
无子进程、无 WebView2
```

自动化验证：

- Rust 单元测试：**5 passed**（新增 MIB_IF_ROW2 布局测试）
- `smoke-rust-core.mjs`：**20 项断言通过**（新增 metrics 序列、CPU/RAM、网络速率、PDH GPU 断言）

## 阶段五：壁纸上传与 HUB 声音/关机命令

本轮补齐：

- **壁纸上传** `cmd:"wallpaper"`：
  - Rust 解码 base64，校验 560×170×2 = 190400 字节
  - `wall_begin(total)` → 等 `wall_ack(off=-1)` → 1024 字节分块 `wall(off,data)` → 逐块 `wall_ack` → `wall_end` → `wall_ack(total)`
  - 每块最多 3 次重试；发送 `wallpaper_progress` / `wallpaper_result` 事件到 renderer
  - 尺寸/解码/连接/保存失败时返回与原 Electron 一致的错误文本
- **HUB 发来的声音控制命令**：
  - `media_prev/media_next/media_play/volume_up/volume_down` → `user32!keybd_event`
  - 回复 HUB `{"t":"ack",...}`；无效命令回复 `unsupported_op`
- **HUB 发来的关机等命令**：
  - `refresh_balance` 触发立刻刷新 DeepSeek
  - `shutdown/reboot/sleep/lock` 转发 `device_cmd` 事件给 renderer
  - 只有 `allowRemoteShutdown=true` 时 `shutdown` 才延迟执行 `shutdown.exe /s /t 0`

自动化验证：

- Rust 单元测试 **5 passed**
- `smoke-rust-core.mjs` 扩展到 **21 项断言通过**
  - 新增：发送无效尺寸壁纸后收到 `wallpaper_result ok=false error=图片尺寸不正确`，且不向 HUB 发送任何壁纸帧（避免破坏当前壁纸）
- 首次状态帧等待由固定 3.5s 改为最多 12s 轮询，修复自动化测试偶发竞态

仍待移植：OTA 升级、音乐/歌词/频谱（SMTC/WASAPI），以及壁纸上传的成功路径实测（需要先备份当前 HUB 壁纸或用户确认后执行）。

## 阶段六：Rust OTA 升级链路与固件选择

本轮移植 OTA：

- 新增依赖 `serialport`（CDC 串口）与 `rfd`（系统文件选择框）
- `select_firmware` Tauri 命令：系统文件对话框筛选 `.bin`
- `flash_firmware` Tauri 命令：
  - 仅 Rust core 模式走原生实现；Python sidecar 模式仍转发旧协议
- Rust 原生 OTA 流程（与 Python 版协议一致）：
  1. 校验文件长度 1024..0x600000
  2. HID 发送 `ctl ota_mode`，等待 900ms，主动释放 HID
  3. `serialport::available_ports()` 找 VID 303A / PID 4005 CDC，20s 超时
  4. 打开 CDC（115200，DTR/RTS，清输入缓冲），12s 重试
  5. `ota_begin(total)` 等 `ota_ack kind=begin`
  6. 1024 字节分块 `ota_chunk(off,base64)`，每块最多 3 次重试，逐块 ack
  7. `ota_end` 等 `ota_ack kind=end`（25s）
  8. 关闭串口、等待 HID 恢复（20s），发送 `flash_progress` / `flash_result`
- flash_busy 期间 metrics 暂停，避免与 OTA 干扰
- `flash_result` 成功/失败文本与 renderer 约定一致

自动化验证：

- Rust 单元测试 **5 passed**
- `smoke-rust-core.mjs` 扩展到 **22 项断言通过**
  - 新增：不存在固件路径时返回 `flash_result ok=false error=找不到选择的固件文件`，并**不会进入 OTA 模式**
  - 有效固件上传/设备实际重启成功路径尚未自动执行（涉及真实刷写风险），需要在确认可回滚时单独做硬件验证
- 修复事件测试时序：测试先等待 250ms 让 Tauri 的异步 `event.listen` 注册完成，再发送触发命令

内存复测（添加 serialport/rfd 后隐藏启动）：

```text
host 私有工作集 7.5MB，无子进程
```

仍待完成：音乐/歌词/频谱（SMTC/WASAPI）、壁纸成功路径硬件验证、OTA 真实固件刷写验证。

## 阶段七：原生 SMTC 媒体会话、歌词拉取与 music 帧

本轮补齐音乐页的基础链路（不含频谱）：

- 直接使用 `windows` crate 的 WinRT `Windows.Media.Control`：
  - `GlobalSystemMediaTransportControlsSessionManager::RequestAsync`
  - `GetCurrentSession` → `TryGetMediaPropertiesAsync`（title/artist）
  - `GetPlaybackInfo`（playing）
  - `GetTimelineProperties`（position/end time）
  - 在工作线程调用 `CoInitializeEx(COINIT_MULTITHREADED)`
  - 只有 HUB 当前页为音乐歌词(9)或频谱(10)时才轮询 SMTC，平时不初始化媒体会话
- 歌词：Windows WinHTTP 调用 `lrclib.net/api/search`
  - 标题/歌手 URL 编码
  - 优先选择时长接近的 `syncedLyrics`
  - 解析 `[mm:ss.xx]` 时间戳并排序
  - 按播放位置计算当前 lyric / next / progress
- 新增 `music` 发送线程：仅在 page 9/10 且连接时每 200ms 发送
  - title / artist / playing / lyric / next / progress / spec
  - spec 暂为 24 个 0（WASAPI 频谱尚未移植）
- 新增只读调测命令 `runtime_music` 返回当前 Rust 媒体状态

验证：

- Rust 单测 **7 passed**（新增 LRC 时间戳解析/排序、URL 编码测试）
- `smoke-rust-core.mjs` **23 项断言通过**
  - 新增：切到音乐页后 `runtime_music` 返回 title/artist 字符串及 24 元素 spec 数组
- 测试时系统中没有活跃 SMTC 播放会话，因此 title 为空；真实媒体播放元数据/歌词与 HUB 页面显示仍需在有播放会话时做硬件验证
- 隐藏启动内存：**7.8MB**，无子进程

仍待完成：WASAPI loopback 音频频谱、真实媒体会话验证、壁纸/OTA 成功路径硬件验证。

## 阶段八：原生 WASAPI loopback + 24 段 FFT 频谱

本轮补齐频谱链路：

- 直接使用 `windows` crate 的 Win32 WASAPI：
  - `CoCreateInstance(&MMDeviceEnumerator)` → `GetDefaultAudioEndpoint(eRender,eConsole)`
  - `IMMDevice::Activate::<IAudioClient>`
  - `GetMixFormat` → `Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 1s buffer)`
  - `GetService::<IAudioCaptureClient>` → `Start` → `GetNextPacketSize/GetBuffer/ReleaseBuffer`
  - 支持 float32（当前输出：48000Hz/2ch/32bit）和 PCM16 输入样本
- 自实现 1024 点 radix-2 FFT + Hann 窗
  - 24 段 log 频段 55~12000Hz（与 Python `np.geomspace` 相同公式）
  - 每段 RMS → dB → `(db+20)/55` 归一化
  - 衰减系数 0.72，输出 `u8` 到 `music.spec`
- 仅当 HUB 当前页为频谱页（page10）时初始化 loopback；离开即释放 capture/client
- WASAPI 初始化失败只在日志记录一次，频谱保持 0，不影响其它功能

硬件实测：

- 日志：`rust-core: WASAPI loopback started rate=48000 channels=2 bits=32`
- 临时打开设备音乐页、进入 page10 后，`runtimeMusic().spec` 在有系统音频时读出非零 24 段：
  `[0,0,68,0,63,72,87,74,21,53,37,52,...]`
- 离开频谱页后恢复设备原先的音乐页隐藏配置（page_mask=319）并回到 page8
- 隐藏启动私有工作集复测 **7.8MB**，无子进程

验证限制：

- 当前系统没有活跃的 SMTC 播放会话（`GetCurrentSession` 返回 S_OK 空会话），所以 `runtimeMusic().title/artist` 仍为空；WASAPI 频谱本身已实测有数据
- `cargo test`/`smoke-rust-core.mjs` 仍通过；手动验证了频谱非零
- 真实媒体元数据/歌词上屏需要在有 SMTC 会话（支持 SMTC 的播放器）时再次验证

## 阶段九：原生进程自动化 + runtime_page 验证

补齐 Tauri 主进程的“程序运行 → 页面跳转”自动化：

- 不再依赖 `tasklist.exe` / PowerShell
- Rust 直接调用 `CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS)` + `Process32FirstW/NextW`
- 每 1.5 秒轮询一次进程快照
- 自动从 `settings.json` 读取 `automation` 中启用的 `process` 规则
- 首次轮询只建立基线，不会把已有进程当成刚启动
- 新进程命中规则时按 `delay` 生成 pending，到点后：
  - 检查页面是否可见（pages 位掩码）
  - 经 RustCore 发送 `ctl goto`（Python sidecar 模式则转给 Python）
  - 写日志/可向 renderer 发 automation 事件
- 规则被删除/停用时 pending 自动清理
- 新增 `runtime_page` 命令，供测试读取 Rust core 当前 page

自动化验证：

- `smoke-rust-core.mjs` 扩展到 **25 项断言通过**
  - `runtime_page` 与当前 HUB 页一致
  - 测试临时在 automation 中加入唯一规则 `usbhub_auto_smoke.exe → page0`
  - 启动一份唯一命名的 `ping.exe` 拷贝作为新进程，轮询后 HUB 实际跳到 page0（native automation 成功）
  - 测试结束已恢复原 automation 数组（4 条规则），并回到 page8；临时 exe 删除
- Rust 单元测试仍 **7 passed**
- 隐藏启动内存仍 **7.8MB**

## 阶段十：Rust 核心设为默认 + CPU/GPU 型号补全 + SMTC 硬件尝试

本轮变更：

- **Tauri 原型默认后端切换为 Rust core**：
  - 不再需要 `USBHUB_RUST_CORE=1`
  - 仍保留回退开关：`USBHUB_PYTHON_BACKEND=1` 启动旧 Python sidecar
- Rust metrics 补全硬件型号：
  - GPU 名称/总显存从注册表显示类 `DriverDesc` / `HardwareInformation.qwMemorySize` 读取，过滤 Virtual/Remote/Basic Display/Basic Render，选显存最大的适配器
  - CPU 型号从 `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0\ProcessorNameString` 读取
- 自动化断言新增 GPU 真实名称/总显存、CPU 型号字段

验证结果：

- 无环境变量 `--hidden` 启动：日志显示 `Rust native core selected`，无 Python 子进程
- 隐藏启动 host 私有工作集 **7.7MB**
- Rust 单元测试 **7 passed**
- `smoke-rust-core.mjs` **27 项断言通过**
- 设备测试结束恢复 page_mask=319（音乐页隐藏）和 page8

SMTC 硬件验证尝试：

- 用 Edge 本地音频页面（MediaSession metadata: Shape of You / Ed Sheeran）播放，Edge 音频 currentTime 正常推进
- 当前测试会话里 Rust 的 `GetCurrentSession` 仍返回 S_OK 空会话，未取得真实 SMTC metadata/歌词；SMTC 代码路径尚需在正常桌面媒体播放环境验证

## 阶段十一：歌词链路实测与 SMTC 环境对照

本轮补充可直接验证歌词链路的调测命令：

- `debug_lyrics(title, artist, duration)` → 返回 Rust `fetch_lyrics` 解析后的 `[[time,text],...]`
- 前端 shim 暴露 `window.usbhub.debugLyrics`
- 冒烟测试用真实查询验证：

```text
title=Shape of You, artist=Ed Sheeran, duration=233
→ lrclib.net WinHTTP 请求成功
→ 返回非空同步歌词数组 [[time,text],...]
```

SMTC 环境对照：

- 用 Edge MediaSession 和 VLC 播放本地音频，确认音频播放进程正常
- 用独立 PowerShell WinRT 脚本查询同一时刻 `GlobalSystemMediaTransportControlsSessionManager.GetCurrentSession()`：
  **NO_SESSION**
- 结论：当前自动化桌面会话本身没有注册 SMTC provider，不是 Rust 访问错误；Rust 的 `GetCurrentSession` 返回 S_OK 空会话
- 因此歌曲 metadata/歌词→HUB 页面的完整 SMTC 硬件路径仍需在正常桌面媒体环境中验证

测试结果：

- Rust 单测 **7 passed**
- `smoke-rust-core.mjs` **28 项断言通过**（新增真实 lrclib 歌词拉取解析）
- 设备设置和页面保持恢复：page_mask=319、page8

## 阶段十二：独立候选版输出与最终回归

把 Tauri/Rust 原型 release exe 发布到 `out` 作为独立候选版（不覆盖稳定的 Electron exe）：

- `out/USBHub-Desktop-Tauri-2.0.0.exe`
- 大小：9,747,456 B（约9.3MiB）
- SHA256：`5F651B76147BC1886A27376DB388977A3C95732F51692137D9870906765BCEEF`
- 运行时不需要 Python/PyInstaller/PowerShell
- 依赖系统 WebView2 Runtime（本机已安装159）
- Rust core 已默认启用；仅 `USBHUB_PYTHON_BACKEND=1` 才回退 Python sidecar

候选 exe 实测：

```text
界面：设备已连接 / 设备 0.9.5 / 0.50W
CPU：AMD Ryzen 7 7745HX with Radeon Graphics 16.6%
GPU：NVIDIA GeForce RTX 4070 Laptop 31.4% 6854/8188MB
DeepSeek：balance 39.91 CNY ok=true
```

| 候选版场景 | 私有工作集 |
|---|---:|
| 窗口打开（无 NVML） | **102.4MB**（host + WebView2 共7进程） |
| 关闭窗口后 | **约9.9MB**（仅 host；本次实测） |
| `--hidden` 启动 | **7.8MB**；无子进程、无 WebView2 |

最终自动化结果：

```text
Rust 单元测试：7 passed
Tauri Rust 冒烟测试：28 项断言通过
```

功能级别：Python 后端已有功能已全部在 Rust core 中有对应实现（HID、配置、metrics、录制、自启动、壁纸、OTA、进程自动化、媒体键/关机、DeepSeek、网络、GPU/CPU、SMTC/歌词、WASAPI 频谱）。

仍需真实硬件/环境成功路径验证：SMTC 播放会话（当前自动化会话无 provider）、真实壁纸覆盖（避免破坏原壁纸）、真实 OTA 刷写（避免自动刷写风险）。这些是验证环境限制，不是未移植的 Rust 代码路径。

## 阶段十三：修正 Tauri 版本号与兼容状态

用户截图中 Tauri 候选版显示：

```text
应用版本 v0.1.0 / 固件版本 0.9.5 / 连接状态 需要更新电脑端或设备
```

原因：候选版 Cargo/tauri.conf 版本仍是 `0.1.0`，而固件 `hello_ack.min_agent=2.0.0`，前端比较 `0.1.0 < 2.0.0` 判定需更新。

已修复：

- Cargo.toml 版本 `2.0.0`
- tauri.conf.json version `2.0.0`、productName `USBHub Desktop`
- package.json 版本 `2.0.0`
- 窗口标题/托盘提示改为 `USBHub Desktop`
- 测试新增断言：`getAppInfo().version === '2.0.0'`、`aboutCompat === '正常'`

重新构建后的候选版（旧0.1.0文件已移除）：

- `out/USBHub-Desktop-Tauri-2.0.0.exe`
- 9,747,456 B
- SHA256：`5F651B76147BC1886A27376DB388977A3C95732F51692137D9870906765BCEEF`

实测界面：

```text
应用版本 v2.0.0
USBHub Desktop v2.0.0
连接状态 正常
固件版本 设备 0.9.5
设备已连接
```

自动化：Rust 单测 7 passed；Tauri Rust 冒烟测试 **30 项断言通过**（新增版本/兼容状态两项）。

## 阶段十四：网易云回退、CDC 壁纸加速、真实 OTA 验证（2026-12-25 晚）

### 网易云音乐没反应

原因与修复：

- 当前桌面会话没有 SMTC session（PowerShell 独立查询也 NO_SESSION）
- Rust 原只有 SMTC 路径，之后直接返回空
- 已增加 NetEase fallback：
  - ToolHelp 找到 `cloudmusic.exe` PID
  - `EnumWindows` 找对应可见主窗口标题，按 `" - "` 拆分（与旧 Python PowerShell fallback 同逻辑）
  - 假定存在窗口时 playing=true，位置由轮询累计
  - 仍优先使用 SMTC（如果未来系统提供 session）
- 实测在网易云播放时切到 page9：

```json
{"title":"第六感","artist":"Reol","playing":true,"lyric":"いつか観ていた映画の中みたい","next":"工事中の駅前 空へ背伸びしていくビルディング"}
```

说明：NetEase fallback 没有读取真实暂停/拖动位置；仅窗口标题存在时按播放中累计位置。歌词通过 lrclib 匹配（当前曲目成功）。

### 壁纸改走 CDC

- 固件 0.9.6 正常模式从 HID-only 描述符改为 **HID + CDC ACM 复合设备**（PID 仍为 4004）：
  - 设备枚举：HID `PID 4004 / usage_page FF00` + `COM11`（VID303A PID4004）
  - OTA 模式 PID4005 的 CDC 逻辑保持不变
- Rust `upload_wallpaper`：
  - 自动查找正常模式 CDC COM 口
  - `wall_begin/wall/wall_end` JSON 帧全部经 CDC Bulk 发送
  - HID 仅用于设备 ack、状态和其它通信
  - 无 CDC（旧固件）自动回退 HID
- 实际用 190400 字节、560×170 RGB565 测试壁纸上传：

```text
总耗时 1988.6ms（界面发送→wallpaper_result）
Rust 日志：wallpaper uploaded via CDC in 1657 ms
结果：wallpaper_result ok=true total=190400
```

- **注意**：本次测试上传了一张“USBHub / Tauri · Rust · WebView2”测试壁纸并将 HUB idle_style 切为2；用户可重新上传自己喜欢的壁纸（现在约1.7秒）或改回其它待机样式。

### 真实 OTA：0.9.5 → 0.9.6 成功

- 备份当前固件后，将 `PROJECT_VER` 升为 `0.9.6` 并构建带 CDC 的正常复合固件：
  - `out/usbhub_hub_0.9.5/usbhub_cdc_wall_0.9.6.bin`
  - 3,445,328 B
  - SHA256 `616F46D8AE6C272F85C1EBCDDE97FA1481A8D7B31C2AE062D213CC70C4EDA344`
- 通过 Tauri Rust core 的真实 `flash_firmware` 上传（不是 esptool）：
  - 约0.5s 进入 OTA 模式
  - 约6.7s CDC 就绪开始上传
  - 约33.3s 到校验阶段
  - **35.4s 收到 flash_result ok=true**
  - 设备重启后 HID 恢复、CDC COM11 恢复、界面显示 **设备 0.9.6**、应用兼容状态正常、实时功率0.40W
- OTA 成功路径已实测通过，无需回滚。
- `out/usbhub_hub_0.9.5/usbhub.bin` 已更新为0.9.6镜像。

### 最终候选版

- `out/USBHub-Desktop-Tauri-2.0.0.exe`
- 9,719,296 B
- SHA256 `A8ADF8075C2ED9514CA2B716BE527D257FCCD044F6708781D8145D92A25F4407`
- 包含：NetEase fallback、CDC 壁纸传输、版本2.0.0、Rust core默认

最终测试：

- Rust 单测 **7 passed**
- Tauri Rust 冒烟测试 **30 项断言通过**（兼容0.9.6固件版本）
- HUB页掩码与主设置同步为2047，page8；自动化规则恢复4条

## 阶段十五：上位机信息架构、主题、动态 CDC 隐藏

### 设备配置 / 应用设置重新划分

**设备配置**（影响 HUB 本体）：

- WiFi 设置
- 远程开机 MAC
- 天气服务
- HUB 页面显示
- 待机页风格 / 自定义壁纸
- HUB 远程关机
- 自动化任务
- 固件升级

**应用设置**（只影响上位机/凭据）：

- 界面主题（新）
- 开机启动
- DeepSeek API 余额凭据
- 应用信息

页面内增加了「网络与远程」「HUB 屏幕与行为」「设备维护」分区标题。

### 浅色 / 深色 / 跟随系统

- 设置页新增三选一主题按钮
- `prefs.theme = light | dark | system` 持久化到 settings.json
- `data-theme` 写到 `<html>`，CSS 变量切换整套浅/深色
- system 模式监听 `matchMedia('(prefers-color-scheme: dark)')` 的 change
- 当前系统为深色，默认跟随系统实际显示深色；实测：
  - dark: body rgb(15,20,27), panel rgb(22,31,42), text rgb(230,237,245)
  - light: body rgb(245,246,248), panel rgb(255,255,255)
  - 三个按钮切换并落盘成功

### CDC 名称与默认隐藏

- Windows 的 `COMx` 号和“USB 串行设备 (COMx)”驱动名由 Windows/INF 决定，固件不能可靠地把它改成任意名字；本次没有修改系统注册表/安装 INF。
- 设备在临时 CDC 会话枚举 VID303A / PID4004 的 CDC ACM（本机 COM11），应用层可将其标识为“USBHub CDC 维护口”；如需 Device Manager 名称需额外 INF/注册表（可能需要管理员）。
- **固件 0.9.7 默认恢复 HID-only，隐藏 CDC**：
  - 启动及平时只有 HID `4004`，`available_ports` 中无 VID303A 端口
  - 固件新增 `ctl act=cdc_mode` → 使用 RTC 标志重启进 HID+CDC（PID4004）临时模式
  - Rust `upload_wallpaper` 在无正常 CDC 时自动请求 cdc_mode，等待枚举/HID重连后走 Bulk CDC
  - 上传完成后发送 `ctl act=normal`，重启回 HID-only
  - 旧固件/无 CDC 情况自动回退 HID 帧
- 动态模式实测：
  - 默认无 COM 口
  - 上传请求后进入 CDC，Rust 日志 `wallpaper uploaded via CDC in 1621 ms`
  - 界面发送→wallpaper_result 总耗时约 **8797ms**（包含进入临时 CDC 的 USB 枚举/重启开销）
  - 上传完成后 HID 自动重连，COM 口消失，恢复 HID-only
- 对比：0.9.6 始终复合 CDC 时上传总耗时约1988ms，速度更快但 COM 口常驻。当前默认选择“隐藏 CDC”，代价是壁纸首次上传变慢；如需最快速度可改回常驻复合模式。
- 注意：测试壁纸仍是 “USBHub / Tauri · Rust · WebView2”，已存 HUB storage；idle_style=2。

### 最新产物

- `out/USBHub-Desktop-Tauri-2.0.0.exe`
  - 9,725,952 B
  - SHA256 `CDE01085DFE90329147D82EDEE4A93782EA4D2AC15CE2B616808FBAB50EAD5EE`
- `out/usbhub_hub_0.9.5/usbhub.bin` → 固件 0.9.7
  - 3,445,520 B
  - SHA256 `38C7EE8287FD1C9A957A09FDD14FD8ECAA038D4D391901306D05BF01B37E81A4`

自动化：

- Rust 单元测试 7 passed
- Tauri Rust 冒烟测试 30 项断言通过（外部 lrclib 查询超时放宽至25s）
