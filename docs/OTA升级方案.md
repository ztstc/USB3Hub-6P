# OTA 升级方案

> 适用固件：ESP32-S3 N16R8 / ESP-IDF v6.0 / 双 OTA 分区
> 对应代码：`firmware/hub/components/ota/`
> 当前版本：`0.9.0`（`firmware/hub/CMakeLists.txt` 的 `PROJECT_VER`）

---

## 0. 结论先行

固件更新保留 **三条路径**，任何一条都不能省：

| 路径 | 谁触发 | 需要联网 | 需要能开机 | 适用场景 |
| --- | --- | --- | --- | --- |
| ~~① 自动检查~~ | ~~设备自己~~ | — | — | **V0.22 已取消**：用户要求去掉自动更新，避免设备在用户不知情时联网装包 |
| ① 手动检查 | 用户在屏上点 | 是 | 是 | **当前唯一联网路径**：关于 → 固件更新 → 重新检查 |
| ③ USB 线刷 | 用户接电脑 | 否 | 否 | 刷错变砖、WiFi 配不上、工厂返修 |

**OTA 只解决"设备还能正常启动且能上网"的情况。** 路径 ③ 是兜底，必须写进说明书，否则一次刷坏就要返厂。

---

## 1. 用户视角：屏上到底怎么操作

### 1.1 路径 ①：自动检查（已取消，留作参考）

> **V0.23（2026-12-02）**：这条路径已**从固件与 UI 两侧同时拆掉**。
> 之前只把 `CONFIG_OTA_AUTO_CHECK_HOURS` 默认值改成 0，但 `ota_lifecycle_task`
> 仍会开机 5 分钟后做一次首次检查——屏幕写着"不自动更新"，后台还在查版本。
> 现在 `hours == 0` 时任务直接退出，连首次检查也不做。

原设计（仅存档）：

1. 设备开机联网后 **5 分钟**检查一次（避开 WiFi 刚关联的抢占）。
2. 之后每 **24 小时**检查一次（`CONFIG_OTA_AUTO_CHECK_HOURS`，设为 0 关闭）。
3. 发现新版本时**不自动下载**，只在"关于"页显示一个红点 + 一行字：
   `发现新版本 v1.1.0`
4. 用户进"设置 → 关于"，点"立即更新"，看到进度条走完，设备自动重启。
5. 重启后新固件自检通过，升级完成；自检不过会自动退回旧版本（见 §5）。

> 为什么默认不自动装：Hub 上挂着正在用的硬盘/键鼠，半夜自动重启会打断用户。等 §8 的"空闲检测"做完再考虑自动安装。

> **HTTPS 的时间前提（V1.9 起由 `components/timesync` 保证）**：`esp-tls` 校验证书有效期读的是
> **系统时间**。没校时的设备时间从 1970 起，握手会以「证书未生效」失败——报错指向证书，
> 真实原因是没联网校时。现在固件在开机时就设 UTC+8、用编译时间兜底，联网后自动 SNTP；
> 手动检查前建议先判 `timesync_valid()`，否则用户看到的是「检查失败：网络或服务器」，
> 会被误导去查网络。

### 1.2 路径 ①：手动检查（当前唯一联网路径）

```
首页 → 左滑到「设置」→ 点「关于」
   → 看到「固件版本 v0.9.0」和「检查更新」按钮
   → 点「检查更新」，按钮变成「检查中…」（约 1~3 秒）
   → 三种结果：
       · 已是最新 v0.9.0        （2 秒后恢复成按钮）
       · 发现 v1.1.0 + 一行更新说明 + 「立即更新」
       · 检查失败：网络或服务器   （可重试）
   → 点「立即更新」→ 进度条 → 「即将重启」→ 自动重启
```

触摸热区按 UI 规格 ≥44×44px；"立即更新"要有二次确认，避免误触打断正在传输的文件。

### 1.3 路径 ③：USB 线刷（兜底）

设备已经开不了机、或 WiFi 死活配不上时使用。**不需要拆壳**，只需要 CH637W 的 7# 口（USB2.0）——它内部就是 ESP32-S3 的 USB-Serial-JTAG。

```
1. 拔掉 Hub 的 5V 供电和上行线
2. 按住 BOOT 键（GPIO0 拉低）不放
3. 插上 7# 口的 USB 线到电脑
4. 松开 BOOT，设备进入下载模式（屏幕不亮是正常的）
5. 电脑上执行：
     python -m esptool --chip esp32s3 -p COMx -b 460800 write_flash @flash_args
   或直接用 build 目录下的合并镜像（见 §4.3）
6. 拔线重插，正常启动
```

量产建议：
- 外壳留一个 Ø2mm 的 BOOT 孔，用卡针戳，不用拆壳。
- 说明书写"网页刷机"比教用户装 Python 更现实——可以用 ESP Launchpad 之类的浏览器工具（Web Serial），但需要自己做页面。

---

## 2. 设备视角：状态机

`ota_get_info()` 返回的结构就是 UI 的唯一数据源，UI 每 200ms 轮询一次，不订阅事件。

```
IDLE ──check──> CHECKING ──┬─> UP_TO_DATE ──(24h/手动)──> CHECKING
                           ├─> AVAILABLE ──install──> DOWNLOADING ──> REBOOT ──> 重启
                           └─> FAILED ──retry──> CHECKING
```

| 状态 | UI 显示 | 可执行操作 |
| --- | --- | --- |
| `OTA_ST_IDLE` | 固件版本 v0.9.0 / 检查更新 | 检查 |
| `OTA_ST_CHECKING` | 检查中…（按钮禁用） | 无 |
| `OTA_ST_UP_TO_DATE` | 已是最新（2 秒后回落） | 检查 |
| `OTA_ST_AVAILABLE` | 发现 v1.1.0 + 更新说明 + 立即更新 | 更新 / 稍后 |
| `OTA_ST_DOWNLOADING` | 进度条 + 百分比（或"下载中…"） | 取消（建议 V1.1 再做） |
| `OTA_ST_REBOOT` | 即将重启，请勿断电（3 秒） | 无 |
| `OTA_ST_FAILED` | 失败原因 + 重试 | 重试 |

**进度为 -1 的含义**：服务器用 chunked 编码、又没在 manifest 里写 `size`，拿不到总大小。UI 要显示不确定进度条（来回扫的条），不要显示 `-1%` 或 `0%`。

---

## 3. 服务器：manifest 与发布流程

### 3.1 目录结构

```
https://ota.example.com/usbhub/
├── manifest.json          # 唯一入口，设备只认这个地址
├── usbhub-0.9.0.bin
└── usbhub-0.9.1.bin
```

### 3.2 manifest.json

```json
{
  "version": "0.9.1",
  "url": "https://ota.example.com/usbhub/usbhub-0.9.1.bin",
  "size": 590480,
  "notes": "修复 3# 口过流误报"
}
```

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `version` | 是 | `主.次.修`，只比较数字，最多 4 段；必须严格大于设备当前版本才会升级 |
| `url` | 是 | 必须是 **HTTPS**，域名要和证书匹配，不能写 IP |
| `size` | 否 | 固件字节数。服务器有 `Content-Length` 时用不上；chunked 时靠它算进度 |
| `notes` | 否 | 一行说明，屏上最多显示约 14 个汉字，超长会截断 |

`size` 取值：

```bash
stat -c%s build/usbhub.bin        # Linux
(Get-Item build\usbhub.bin).Length # PowerShell
```

### 3.3 发布步骤

```bash
# 1. 改版本号（唯一可信来源）
#    firmware/hub/CMakeLists.txt: set(PROJECT_VER "0.9.1")

# 2. 编译
idf.py build

# 3. 上传固件（文件名带版本，方便回查）
scp build/usbhub.bin server:/var/www/ota/usbhub/usbhub-0.9.1.bin

# 4. 改 manifest.json（先别覆盖线上，传到临时名）
#    5. 校验：curl 看 Content-Length 和 200
curl -I https://ota.example.com/usbhub/usbhub-0.9.1.bin

# 6. 原子替换 manifest（避免设备读到半个文件）
mv manifest.json.new manifest.json
```

nginx 只要正常返回静态文件即可，`Content-Length` 自动有；不要开 `gzip` 压 `.bin`，会让 `esp_https_ota` 拿到错误的长度。

### 3.4 灰度与回退

- **灰度**：manifest 只能指向一个版本。要灰度就按设备分组给不同 URL（比如按 MAC 尾号分配两个 manifest 地址），或者在服务端按 `User-Agent`/查询参数返回不同 JSON。当前固件固定读 `CONFIG_OTA_MANIFEST_URL`，最省事的灰度方式是"先手动给 3~5 台内测机刷，观察 24 小时再全量"。
- **回退**：把 manifest 的 `version` 改回旧版本号，设备**不会**降级——`ver_cmp()` 只认"新版本大于当前版本"。真正的回退依赖设备自身的启动回滚（§5），或者让用户走 USB 线刷。
- 如果确实需要"远程强制降级"，要在 manifest 加 `"force": true` 并改比较逻辑，当前版本没做。

---

## 4. 分区、镜像与安全

### 4.1 分区表（`firmware/hub/partitions.csv`）

| 分区 | 偏移 | 大小 | 用途 |
| --- | --- | --- | --- |
| `nvs` | `0x9000` | 24KB | WiFi 凭据、用户设置 |
| `otadata` | `0xF000` | 8KB | 记录当前从 `ota_0` 还是 `ota_1` 启动 |
| `phy_init` | `0x11000` | 4KB | 射频校准 |
| `ota_0` | `0x20000` | 4MB | 固件槽 A |
| `ota_1` | `0x420000` | 4MB | 固件槽 B |
| `storage` | `0x820000` | 7MB | SPIFFS：字库、图片、日志 |

- 当前固件 590KB，接完 LVGL（约 300KB）+ 字库 341KB（编译后）预计 1.2~1.6MB，4MB 槽足够。
- **`otadata` 不能删**。没有它，二级引导器不会去 `ota_0/ota_1` 找固件，设备直接不启动。
- 首次烧录必须写 `ota_data_initial.bin`（`idf.py flash` 会自动带上）。

### 4.2 完整性

| 层 | 机制 | 谁保证 |
| --- | --- | --- |
| 传输 | TLS 1.2+，证书包校验域名 | `esp_crt_bundle` |
| 镜像 | 镜像头里的 SHA256，引导器启动前校验 | bootloader |
| 写入 | `esp_https_ota_finish()` 校验长度与描述符 | `esp_https_ota` |

manifest 里**没有**放 sha256：真正的一致性由镜像描述符保证，manifest 多一个字段只会多一个可能写错的地方。

### 4.3 合并镜像（产线用）

```bash
cd build
esptool.py --chip esp32s3 merge_bin -o usbhub-full.bin \
  --flash_mode dio --flash_size 16MB \
  0x0     bootloader/bootloader.bin \
  0x8000  partition_table/partition-table.bin \
  0xf000  ota_data_initial.bin \
  0x20000 usbhub.bin
```

产线只刷这一个文件，避免漏刷 `otadata` 导致不开机。

---

## 5. 回滚：升级失败怎么自救

配置（`sdkconfig.defaults`）：

```ini
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y
```

流程：

1. 新固件写入另一个槽，`otadata` 指向新槽，重启。
2. 新固件第一次启动，状态是 `ESP_OTA_IMG_PENDING_VERIFY`。
3. 固件跑完自检后调用 `ota_mark_valid()` → `esp_ota_mark_app_valid_cancel_rollback()`，状态转正。
4. 如果在确认之前**崩溃、看门狗复位、反复重启**，bootloader 判定新固件不可用，把 `otadata` 切回旧槽，自动回滚。

**确认时机很关键。** ~~原本是开机固定 30 秒后无条件调用~~ —— 那个做法等于关掉了回滚保护：
一个"能启动但屏幕不亮 / 总线全挂"的固件同样会被判定为健康。

**2026-12-06 已改为自检驱动**（`main.c` 的 `self_check_ok()` / `wait_self_check()`）：

```c
#define OTA_VALID_DELAY_MS        (30 * 1000)   /* 先给 UI/总线起步时间 */
#define OTA_SELFTEST_TIMEOUT_MS   (15 * 1000)   /* 自检最长等待 */

vTaskDelay(pdMS_TO_TICKS(OTA_VALID_DELAY_MS));
if (wait_self_check(OTA_SELFTEST_TIMEOUT_MS)) {
    ota_mark_valid();                            /* 通过才确认 */
} else {
    ESP_LOGE(TAG, "自检未通过，不确认固件；下次上电将自动回滚");
}
```

三条判据（都可在真机观测，不需要额外加探针）：

| # | 判据 | 说明 |
| --- | --- | --- |
| ① | `bsp_display_ready() && ui_is_running()` | 屏幕初始化成功且 LVGL 主循环真的跑起来了。**未启用显示时按无屏版本放行**，否则每个无屏固件都会被判坏 |
| ② | （含在 ① 内）面板 init 成功 | `bsp_display_ready()` 是 `s_panel != NULL`，比只看"有没有调过 init"更实 |
| ③ | `hub.seq` **两次采样间递增** | 证明 CH637 SMBus 通信正常、采集任务在跑。判"变过"而不是"非零"，因为后者在采集停摆时也可能非零 |

**失败时不重启**：故意让失败的这一版留在屏幕上，便于排障；引导器会在下次上电时回滚。
这样避免"刚升级就无限重启"的观感。

**注意**：回滚只回退到"上一个能启动的版本"。理论上这三条判据已经覆盖了"能启动但功能坏了"的
主要情形（屏坏、总线坏），但如果坏的是"某一路 INA3221 失联"这种局部问题，判据 ③ 仍会通过。
要更严可以再要求 `bsp_touch_ready()`，代价是无触摸板子的固件永远无法转正 —— 需要你决定取舍。

**注意**：回滚只回退到"上一个能启动的版本"，不会修复"新版本能启动但功能坏了"的情况。后者只能靠用户手动降级（USB 线刷）或再发一版。

---

## 6. 代码接口

```c
esp_err_t ota_init(void);            // 开机调一次，读当前版本，不联网
void      ota_check_async(void);     // 非阻塞检查，内部起任务
void      ota_install_async(void);   // 非阻塞下载，state 必须是 AVAILABLE
const ota_info_t *ota_get_info(void);// UI 每 200ms 轮询
void      ota_mark_valid(void);      // 自检通过后确认，取消回滚
```

UI 轮询示例（LVGL 定时器里）：

```c
static void ota_ui_timer_cb(lv_timer_t *t)
{
    const ota_info_t *o = ota_get_info();
    switch (o->state) {
    case OTA_ST_AVAILABLE:
        lv_label_set_text_fmt(lbl, "发现新版本 v%s", o->new_ver);
        lv_obj_clear_flag(btn_update, LV_OBJ_FLAG_HIDDEN);
        break;
    case OTA_ST_DOWNLOADING:
        if (o->progress < 0) lv_bar_set_value(bar, 0, LV_ANIM_OFF); // 不确定态
        else                 lv_bar_set_value(bar, o->progress, LV_ANIM_OFF);
        break;
    case OTA_ST_FAILED:
        lv_label_set_text(lbl, o->err);
        break;
    default: break;
    }
}
```

**线程安全**：`ota_get_info()` 返回的是内部静态结构的指针，写操作都加了互斥锁，但读没有。UI 只读几个 int/char 字段，最坏情况读到半新半旧的字符串，不会崩。如果要严格一致，就在 UI 侧加一个 `ota_info_t` 本地副本 + 一把锁，或把接口改成 `ota_get_info(ota_info_t *out)`。

---

## 7. 配置项

| Kconfig | 默认 | 说明 |
| --- | --- | --- |
| `CONFIG_OTA_MANIFEST_URL` | `https://ota.example.com/usbhub/manifest.json` | **上线前必须改** |
| `CONFIG_OTA_AUTO_CHECK_HOURS` | **`0`** | **V0.22 起默认关闭**（0 = 不自动检查）。代码保留该选项，但 UI 不再提供开关；要恢复自动检查须同时改 Kconfig 与 UI |
| `CONFIG_NETWIFI_SSID` | `YOUR_SSID` | **开发期回退值**；量产后由配网页写 NVS 覆盖，NVS 优先 |
| `CONFIG_NETWIFI_PASSWORD` | 空 | WPA/WPA2 密码，开放网络留空；同样可被 NVS 覆盖 |
| `CONFIG_NETWIFI_AP_SSID` | `USBHub` | SoftAP 名称**前缀**；完整 SSID 由 `netwifi_get_ap_ssid()` 运行时拼成 `USBHub-XXXX`（XXXX = WiFi STA MAC 末两字节的十六进制），每台设备唯一 |
| `CONFIG_NETWIFI_MAX_RETRY` | `0` | 0 = 断网后无限重连 |
| `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` | `y` | 回滚开关 |
| `CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP` | `n` | **不要打开**，明文升级等于给攻击者留后门 |
| `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_DEFAULT_FULL` | `y` | 内置主流 CA，Let's Encrypt 可用 |

用自签证书时：把 CA 转成 PEM，放 `components/ota/certs/ca.pem`，改 `CONFIG_MBEDTLS_CERTIFICATE_BUNDLE_CUSTOM=y` 并指定路径；不要为了省事关掉校验。

---

## 8. 当前缺口（按优先级）

| # | 缺口 | 影响 | 建议 |
| --- | --- | --- | --- |
| 1 | ~~固件没有 WiFi 初始化~~ **V0.11 已解决；V0.12 已补配网** | `components/netwifi` 现有 STA + NVS 凭据 + SoftAP + HTTP 配网页：`netwifi_scan()` / `netwifi_apply_config()` / `netwifi_forget()` / `netwifi_start_provisioning()` / `netwifi_stop_provisioning()`；手机连 `USBHub-3F2A` 打开 `192.168.4.1` 选 SSID 输密码，`POST /connect` 写 NVS 并立即重连。`netwifi_is_ready()` 在 `IP_EVENT_STA_GOT_IP` 后才为真；无凭据时**驱动仍初始化、不发起连接**，`netwifi_wait_ready()` 立即返回 false，OTA 不会白等 30s | AP 名已由 `netwifi_get_ap_ssid()` 从 WiFi STA MAC 派生，无需手改；GUI 必须调该 API 显示热点名。`NETWIFI_SSID/PASSWORD` 只作开发期回退，量产走配网页 |
| 2 | UI 没接 `ota_get_info()` | 用户看不到版本/进度 | 见 §6 轮询示例，落到"关于"页 |
| 3 | 没有 HTTPS 服务器 | 只能本地测试 | 先用内网 nginx + 自签证书跑通，再换正式域名 |
| 4 | 没有"稍后提醒" | 每次开机都弹新版 | 在 NVS 存 `skip_version`，同版本不再提示 |
| 5 | 没有下载取消 | 用户点了只能等 | `esp_https_ota_abort()` 已经具备条件，加个标志位即可 |
| 6 | 没有差分升级 | 每次全量 ~1MB | 当前规模没必要；固件超 3MB 再考虑 |
| 7 | 没有空闲检测 | 自动安装会打断传输 | 读 CH637W 端口电流，全部 <100mA 持续 5 分钟才允许自动装 |

**联网前置（V0.12 已落地）**：`components/netwifi` 提供 `netwifi_init()` / `netwifi_is_ready()` / `netwifi_wait_ready()` / `netwifi_state_str()`。`app_main()` 非阻塞启动，`ota_lifecycle_task()` 每次检查前先过 `netwifi_is_ready()`；**无凭据时不再跳过 WiFi 驱动**（扫描与配网页仍可用），只是不发起连接，也不会反复重试占位 SSID 刷日志。

**凭据优先级**：NVS 命名空间 `netwifi` 的 `ssid` / `pass` > Kconfig `NETWIFI_SSID/PASSWORD`。配网页 `POST /connect` 调用 `netwifi_apply_config()` 写 NVS 后立即 `esp_wifi_connect()`；`netwifi_forget()` 清 NVS 并断开。这是用户"WiFi 怎么连、密码怎么输"的落地路径，GUI 侧对应 `wifi` / `wifi-scan` / `wifi-prov` 三页，见 `docs/UI规格说明.md` §4.2 与 `docs/GUI与硬件功能对齐.md` §3.2。**V0.13 补充**：同一配网页还接收可选的 `mac` 字段（开机目标 MAC），`prov_post()` 顺带 `wol_parse_mac()` + `wol_set_target()` 写 NVS `wol/mac`；MAC 非法只回显「格式非法，未保存」，**不影响 WiFi 凭据保存，也不影响本节描述的 OTA 联网前置**。

**首次联网后的 OTA 时序**：配网成功 → `IP_EVENT_STA_GOT_IP` → `netwifi_is_ready()` 为真 → 下一次 `try_ota_check()`（首次检查在开机 5 分钟后，之后每 24h）才会真正拉 manifest。因此**刚配完网不会立刻弹更新**，用户也可在"关于"页手动点检查更新立即触发。

**最小可用路径**：手机配网写入 NVS → "关于"页手动检查 → 手动安装。

> **V0.22**：自动检查已按用户要求取消。理由是 OTA 与端口供电完全独立（ESP32 只读 CH637W），自动联网装包对用户没有可见收益，却可能在关键时刻占用 WiFi 与 Flash 写带宽。

---

## 9. 落地检查清单

- [ ] 凭据已就绪：配网页写 NVS 的 `netwifi:ssid/pass`，或开发期 `NETWIFI_SSID` / `NETWIFI_PASSWORD`；串口能看到"已拿到 IPv4"，`netwifi_state_str()` 返回 `已连接 · -XX dBm`
- [ ] 串口能看到 `netwifi` 打印的 AP 名（形如 `USBHub-XXXX`），且与 GUI 显示的热点名一致；手机能打开 `192.168.4.1` 并完成一次 `POST /connect`
- [ ] `CONFIG_OTA_MANIFEST_URL` 改成真实域名，且是 HTTPS
- [ ] 服务器证书链完整（`curl -I` 不报证书错误）
- [ ] `manifest.json` 的 `url` 能直接下载到 `.bin`，`Content-Length` 正确
- [ ] `PROJECT_VER` 每次发版都递增，且和 manifest 的 `version` 一致
- [ ] 首次烧录包含 `ota_data_initial.bin`
- [ ] 故意传一个坏固件，确认 15 秒自检超时后**不**确认有效、下次上电自动回滚
- [ ] 断网状态下点"检查更新"，确认 8 秒超时后显示"检查失败"而不是卡死
- [ ] 下载中拔网线，确认不崩溃、可重试
- [ ] USB 线刷流程实测一遍（BOOT 键 + 7# 口）
- [ ] 说明书里写了线刷步骤和 BOOT 孔位置

---

## 10. 时间与流量估算

| 项 | 数值 | 说明 |
| --- | --- | --- |
| 当前固件 | 590KB | `0x93290` 字节 |
| 接完 LVGL + 字库 | 1.2~1.6MB | 字库 341KB（编译后 `.rodata`），LVGL 约 300KB |
| 2.4GHz 实测吞吐 | 200~500KB/s | 受路由器、干扰影响 |
| 全量升级耗时 | 3~9 秒 | 不含检查与重启 |
| 每月流量（1000 台，月更一次） | 1.2~1.8GB | 可接受 |

升级期间屏幕必须显示"正在写入，请勿断电"。写到一半断电不会变砖（另一个槽还是好的），但会浪费一次下载。
