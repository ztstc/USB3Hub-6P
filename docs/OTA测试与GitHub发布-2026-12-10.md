# OTA 真机测试 + GitHub 发布指南（2026-12-10）

## 1. 本轮真机 OTA 测试结果

测试拓扑：

```text
ESP32-S3 demo 板（WiFi 192.168.10.23）
        │ HTTPS/HTTP
        ▼
PC 192.168.10.2:8000（python -m http.server）
        │
        ├── demo/release/manifest.json
        └── demo/release/usbhub_demo.bin
```

测试过程：

1. 当前设备 `0.9.0`，本地 manifest 指向 `0.9.1`；
2. 设置 → 关于 → 检查更新：识别到 `0.9.1`；
3. 立即更新：下载进度 1%→…→87%→100%；
4. 自动重启，状态栏显示 **当前 0.9.1**；
5. 再次手动重启，仍然是 `0.9.1`，说明 `ota_mark_valid()` 已取消回滚。

### 过程中修掉的两个真 bug

#### ① 检查更新返回 HTTP 0

第一次检查返回：

```text
ota: HTTP 0 for http://192.168.10.2:8000/demo/release/manifest.json
```

服务器明明返回 200。原因是 `http_get()` 只调用了
`esp_http_client_open()`，**没有调用 `esp_http_client_fetch_headers()`**：

- 不读响应头，`get_status_code()` 还是 0；
- 后续 `read()` 也读不到 body。

修复：

```c
int content_length = esp_http_client_fetch_headers(c);
bool chunked = esp_http_client_is_chunked_response(c);
if (content_length < 0 && !chunked) { ...失败... }
```

修复后本地 OTA 全流程通过，HTTPS GitHub 也走同一条路径。

#### ② 进度条卡在 0

更新页是**一次性 builder**，建好后不会自己轮询 `ota_get_info()`：

- 检查完成：页面还停在“正在检查”，必须退出重进才看到“有新版本”；
- 下载中：`progress` 在后台变化，但页面没有重建，进度条一直 0。

修复：`ui_shell_refresh_header()` 每秒检查一次当前子页是否是更新页，
状态或进度变化 ≥2% 就 `ui_shell_rebuild_sub()`。现在：

- 检查完成 1 秒内出现“立即更新”；
- 下载中进度条每秒前进，不再卡 0；
- 代价是下载期间每秒重建一次子页，可接受。

> 最终固件已恢复为 `0.9.0`、GitHub 地址占位、只允许 HTTPS，
> 本地 HTTP 测试开关已关闭。

### ③ 用 USB 刷回旧版时要同时写 otadata

OTA 后 `otadata` 指向 `ota_1`。只写 `0x20000` 的 app 不会切回
`ota_0`，设备仍会启动 OTA 装进去的 0.9.1。正确恢复命令：

```powershell
python -m esptool -p COM3 -b 460800 --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-size 16MB --flash-freq 80m \
  0x20000 build\usbhub_demo.bin \
  0xf000  build\ota_data_initial.bin
```

## 2. GitHub 实测（ztstc/usbhub-ota）

本地测试通过后，已实际用 GitHub 仓库跑了一遍：

```text
仓库：https://github.com/ztstc/usbhub-ota
manifest：demo/release/manifest.json
固件：demo/release/usbhub_demo.bin（直接放 repo，用 raw 下载）
版本：0.9.1（后续 0.9.2 波形刷新、0.9.3 PWM 背光、0.9.4 触摸命中区、0.9.5 天气反馈/异常热区，仓库已更新）
```

设备当前为 0.9.0 时：

1. 设置 → 关于 → 检查更新 → 识别 0.9.1；
2. 立即更新 → GitHub raw 下载；
3. 进度日志 1% → 38% → 87% → 89% → 100%；
4. 自动重启 → 当前 0.9.1；
5. 端口状态页已是新版排版（见 `端口状态排版修复-2026-12-10.md`）。

> 这里没有用 GitHub Release asset，而是把 bin 直接放在 repo 里，
> manifest 指向 raw 地址。3MB 文件在 GitHub 仓库限制内，测试更方便。
> 正式发布仍建议用 Release asset，避免仓库越来越大。

manifest 实际内容：

```json
{
  "version": "0.9.1",
  "url": "https://raw.githubusercontent.com/ztstc/usbhub-ota/main/demo/release/usbhub_demo.bin",
  "size": 2995344,
  "notes": "优化端口状态排版：1#-6# 两列对齐，状态不再压到右列",
  "project": "usbhub_demo"
}
```

## 3. GitHub 仓库应该怎么建

### 2.1 仓库结构

建议单独建一个 **public** 仓库，例如 `usbhub-ota`：

```text
usbhub-ota/
├── README.md
├── demo/
│   └── release/
│       └── manifest.json
└── hub/
    └── release/
        └── manifest.json
```

固件会自动拼：

```text
<CONFIG_OTA_MANIFEST_URL>/<通道>/release/manifest.json
```

demo 板通道是 `demo`，正式板是 `hub`。  
所以 `CONFIG_OTA_MANIFEST_URL` 只填**基础地址**：

```text
https://raw.githubusercontent.com/<你的用户名>/usbhub-ota/main
```

不要填到 `/demo`，也不要填 `manifest.json`。

### 2.2 创建仓库

网页方式：

1. GitHub → New repository；
2. 名称 `usbhub-ota`；
3. 选 **Public**（私有仓库的 raw 需要 token，设备没有鉴权，不要用私有）；
4. 勾选 Add a README；
5. Create repository。

命令行方式（已装 git）：

```bash
mkdir usbhub-ota
cd usbhub-ota
git init
git remote add origin https://github.com/<你的用户名>/usbhub-ota.git
mkdir -p demo/release hub/release
# 放 manifest 文件
git add .
git commit -m "add OTA manifests"
git branch -M main
git push -u origin main
```

如果装了 GitHub CLI：

```bash
gh repo create <你的用户名>/usbhub-ota --public --source=. --remote=origin --push
```

### 2.3 demo 通道 manifest

`demo/release/manifest.json`：

```json
{
  "version": "0.9.1",
  "url": "https://github.com/<你的用户名>/usbhub-ota/releases/download/v0.9.1/usbhub_demo.bin",
  "size": 2995216,
  "notes": "修复 OTA 检查、优化滑动",
  "project": "usbhub_demo"
}
```

字段说明：

| 字段 | 必填 | 说明 |
|---|---|---|
| `version` | 是 | 必须比设备当前版本新；否则显示“已是最新” |
| `url` | 是 | 固件 bin 的直链，建议 GitHub Release asset |
| `size` | 否 | 字节数；用于下载进度，chunked 时也可缺省 |
| `notes` | 否 | 显示在更新页的说明 |
| `project` | 建议 | demo 必须 `usbhub_demo`，正式板 `usbhub`；设备会校验 |

`hub/release/manifest.json` 把 URL 换成 `usbhub.bin`，`project` 换成 `usbhub`。

### 2.4 上传固件到 Release

1. 仓库 → Releases → Draft a new release；
2. Tag 填 `v0.9.1`（与 manifest 里的 URL 一致）；
3. 上传 `usbhub_demo.bin`；
4. Publish release；
5. 复制 asset 的真实下载地址，填到 manifest 的 `url`；
6. 提交 manifest 到 `main`。

地址形如：

```text
https://github.com/<用户>/usbhub-ota/releases/download/v0.9.1/usbhub_demo.bin
```

### 2.5 让固件指向仓库

改 `firmware/hub/sdkconfig`（或 menuconfig）：

```text
CONFIG_OTA_MANIFEST_URL="https://raw.githubusercontent.com/<用户>/usbhub-ota/main"
```

然后重新编译烧录：

```bash
idf.py build
idf.py -p COM3 flash
```

设备路径会自动变成：

```text
https://raw.githubusercontent.com/<用户>/usbhub-ota/main/demo/release/manifest.json
```

### 2.6 发新版流程

1. 改 `CMakeLists.txt` 的 `PROJECT_VER`（例如 `0.9.2`）；
2. `idf.py build`；
3. 新建 tag `v0.9.2`，上传新的 `usbhub_demo.bin`；
4. 更新 `demo/release/manifest.json` 的 `version`/`url`/`size`/`notes`；
5. 推送 manifest；
6. 设备检查更新。

## 4. 注意事项

- **仓库必须 public**：raw.githubusercontent.com 对私有仓库需要 token，设备没有。
- **版本必须递增**：manifest `version` 不能等于当前版本。
- **project 必须匹配**：demo 是 `usbhub_demo`，正式板是 `usbhub`；不匹配会被设备拒绝，这是防止刷错板型的护栏。
- **asset 文件名**要与 URL 一致；大小可用 `Get-Item` 获取。
- 国内访问 raw.githubusercontent.com 可能不稳定；如果经常失败，可以把 manifest 放到可信 HTTPS 静态服务器，或 GitHub Pages（同样 public）。
- 不要把 GitHub token 写进固件/仓库；当前 OTA 只做 HTTPS + 版本/project 校验，没有 token 鉴权。
- 回滚：`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`，新固件启动后必须通过自检并调用 `ota_mark_valid()`，否则下次上电回滚。本轮实测重启后仍保持 0.9.1，说明确认成功。
