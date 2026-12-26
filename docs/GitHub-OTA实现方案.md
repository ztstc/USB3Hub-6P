# GitHub OTA 实现方案

> 只存固件的独立仓库 + 双通道（正式版 / demo 版）
> 对应代码：`components/ota/`、`tools/ota_init_repo.py`、`tools/ota_publish.py`

---

## 一、整体结构

```
源码仓库（你正在看的这个）
  firmware/hub/                 ← 源码 + 构建
  tools/ota_init_repo.py        ← 建 OTA 仓库
  tools/ota_publish.py          ← 发布固件
           │
           │ 发布：把 bin + manifest 推到 ↓
           ▼
OTA 仓库（独立，只存固件，不含源码）
  hub/release/manifest.json     ← 正式版通道
  hub/release/usbhub-0.9.0.bin
  demo/release/manifest.json    ← demo 版通道
  demo/release/usbhub_demo-0.9.0.bin
           │
           │ 设备联网拉取
           ▼
设备（esp_https_ota）
```

**两个仓库分开的理由**：OTA 仓库的每次提交都是二进制（1.8MB×2）。
如果混在源码仓库里，源码仓库会迅速膨胀到几百 MB，clone 一次要等很久。
分开后源码仓库永远轻量，OTA 仓库可以随便加历史版本。

---

## 二、双通道：为什么必须分，怎么保证不混

### 2.1 混装的后果

| | hub 通道 | demo 通道 |
| --- | --- | --- |
| 目标板 | 自绘 HUB 主板 | OSPTEK 3.02" demo 板 |
| 电流采样 | INA3221 ×2，真实测量 | **无，数据是生成的** |
| 端口管理 | CH637W，真实速率 | **无** |
| 屏上标识 | 显示 USB 速率 | 显示「演示数据」 |

把 demo 固件刷到正式板：**设备能开机、能滑动、背光亮、界面完整** ——
只是电流全是假的。这类故障最难查，因为所有外在表现都"正常"。

### 2.2 三层防护

**第一层：仓库目录分离**

```
hub/release/manifest.json    demo/release/manifest.json
```

两个通道各有独立清单，发布一个不会覆盖另一个。

**第二层：编译期 project_name 分离**

`firmware/hub/CMakeLists.txt` 按板型决定工程名：

```cmake
if(IS_DEMO)
    set(APP_PROJECT_NAME usbhub_demo)   # demo 板
else()
    set(APP_PROJECT_NAME usbhub)        # 正式板
endif()
project(${APP_PROJECT_NAME})
```

产物因此变成 `usbhub.bin` / `usbhub_demo.bin`，**两个 bin 在 build 目录里
不共存覆盖**，发布时也不会拿错。`project_name` 会写进 `esp_app_desc`。

**第三层：安装前校验**

manifest 里带 `project` 字段，固件安装前比对：

```c
if (m.project[0] && strcmp(m.project, self_name) != 0) {
    set_state(OTA_ST_FAILED, "固件版本类型不匹配");
    return;                       // 拒绝安装
}
```

`project` 为空时放行（兼容老 manifest，不会把既有部署弄坏）。

发布脚本也有同样的检查——拿错 bin 直接拒绝发布，连仓库都进不去。

### 2.3 通道由板型决定，不给配置开关

这是刻意的：**多一个可配项就多一个能配错的地方**。

```c
#ifdef CONFIG_BSP_BOARD_OSPTEK
    const char *ch = "demo";
#else
    const char *ch = "hub";
#endif
```

板型是从硬件配置推导的，不可能与实物不符。用它决定通道，
"把 demo 板配成 hub 通道"这种错就彻底不可能发生。

---

## 三、URL 约定

`CONFIG_OTA_MANIFEST_URL` **只填基础地址**，不带通道目录：

```
https://raw.githubusercontent.com/OWNER/usbhub-ota/main
```

固件按板型补成：

```
正式板 → .../main/hub/release/manifest.json
demo 板 → .../main/demo/release/manifest.json
```

拼装逻辑在 `ota_channel.h`（纯函数，18 项 host 单测）。处理的边界：

- 基础地址末尾多余的 `/` 会被去掉（`//hub` 有些服务器会 404，不能赌）
- 缓冲不足时**拒绝而不是截断**（截断的 URL 一定 404，不如明确失败）

---

## 四、GitHub 的两个选择

### 4.1 raw 文件（本方案默认）

```
https://raw.githubusercontent.com/OWNER/REPO/main/hub/release/manifest.json
```

优点：**一次 commit 就是发布**，没有额外步骤。

限制：单文件 100MB（固件 1.8MB，远低于）。

### 4.2 GitHub Release

```
https://github.com/OWNER/REPO/releases/download/v0.9.1/usbhub.bin
```

优点：单文件 2GB、地址带 tag 长期稳定、能归档历史版本。

**关键：Release 的下载 URL 会 302 跳转到 CDN。**

查过源码确认可行：

| 项 | 值 | 出处 |
| --- | --- | --- |
| `esp_http_client` 默认跟重定向次数 | **10** | `esp_http_client.c:163` `DEFAULT_MAX_REDIRECT = 10` |
| `esp_https_ota` 是否覆写 | 否 | 不设 `max_redirection_count`，沿用默认 |

所以 `esp_https_ota` **能直接吃 Release 的 302 → CDN**，设备端不用改任何代码。
证书也没问题：两处都挂了 `crt_bundle_attach`，覆盖主流 CA。

> 什么时候该换 Release：需要保留多个历史版本供灰度/回退时。
> 现在只有两个通道各一个版本，raw 更简单。

---

## 五、完整操作流程

### 5.1 首次：建仓库

```bash
# 1. 在 GitHub 网页建一个空仓库，例如 usbhub-ota（不要初始化 README）

# 2. 本地建目录并配好结构
python tools/ota_init_repo.py --dir ../usbhub-ota \
       --remote git@github.com:你的用户名/usbhub-ota.git

# 3. 推上去
cd ../usbhub-ota
git push -u origin main
```

脚本会建好 `.gitignore`（只允许 bin/json/README）、两个通道目录、README。

### 5.2 把仓库地址写进固件

```bash
idf.py menuconfig
# Component config → USB Hub OTA → Manifest URL
# 填：https://raw.githubusercontent.com/你的用户名/usbhub-ota/main
```

**注意只填到 `main` 为止，不要带 `/hub/`**。

### 5.3 发布固件

```bash
cd firmware/hub

# 正式版
idf.py build                                    # → usbhub.bin
python ../../tools/ota_publish.py --repo-dir ../../usbhub-ota --channel hub --notes "修复 3# 口误报"

# demo 版（先打开 CONFIG_BSP_BOARD_OSPTEK=y）
idf.py build                                    # → usbhub_demo.bin
python ../../tools/ota_publish.py --repo-dir ../../usbhub-ota --channel demo --notes "演示版同步"

# 两个一起
python ../../tools/ota_publish.py --repo-dir ../../usbhub-ota --channel both --notes "同步更新"

# 推送
cd ../../usbhub-ota && git add -A && git commit -m "release v0.9.1" && git push
```

脚本会：
1. 从 build 目录找对应 bin
2. **读 bin 里的 project_name 校验通道**（拿错文件会拒绝）
3. 复制成 `usbhub-0.9.1.bin` / `usbhub_demo-0.9.1.bin`
4. 生成 manifest（version/url/size/notes/project 全部自动填）

### 5.4 版本号必须递增

```cmake
# firmware/hub/CMakeLists.txt
set(PROJECT_VER "0.9.0")   ← 发布新版时改这里
```

固件只认"**新版本大于当前版本**"。如果 manifest 的 version 与设备当前
相同或更小，UI 显示"已是最新"，不会安装。

> 回退：OTA **不支持降级**。只能靠设备自身的启动回滚（新固件连续启动失败
> 自动回旧分区），或 USB 线刷。详见 `docs/OTA升级方案.md` §1.3。

---

## 六、manifest 字段

```json
{
  "version": "0.9.1",
  "url": "https://raw.githubusercontent.com/OWNER/usbhub-ota/main/hub/release/usbhub-0.9.1.bin",
  "size": 1774064,
  "notes": "修复 3# 口过流误报",
  "project": "usbhub"
}
```

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `version` | 是 | 只比较数字，最多 4 段。必须严格大于设备当前版本 |
| `url` | 是 | 必须 HTTPS。域名要与证书匹配，不能写 IP |
| `size` | 否 | 有 `Content-Length` 时用不上；chunked 时靠它算进度 |
| `notes` | 否 | 屏上最多约 14 个汉字，超长截断 |
| `project` | 建议 | 固件归属，设备校验防混装 |

---

## 七、踩过的坑（都是实测出来的）

### 7.1 `esp_app_desc` 的 magic 随芯片不同

发布脚本要读 bin 里的 `version` / `project_name`，靠 magic 定位结构。

**ESP32 系列 magic 高位固定 0xABCD，低位是芯片标识**：

```
ESP32-S3 → 0xABCD5432
```

我最初凭印象写成 `0xABCDEF12`，跑一次就报 magic 不符。
正确值在 `esp_app_desc.h` 里，**必须查源码，不能凭记忆**。

### 7.2 `project()` 名必须在读 sdkconfig 之前确定

`CONFIG_BSP_BOARD_OSPTEK` 是 sdkconfig 里的值，但 `project()` 调用时
sdkconfig 还没被 IDF 加载。所以 `CMakeLists.txt` 里直接读 sdkconfig 文本：

```cmake
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig" _sdk_lines)
foreach(_l IN LISTS _sdk_lines)
    if(_l STREQUAL "CONFIG_BSP_BOARD_OSPTEK=y")
        set(IS_DEMO ON)
    endif()
endforeach()
```

### 7.3 `.gitkeep` 必须加白名单

`.gitignore` 写成"只允许 bin/json"时，空目录里的 `.gitkeep` 也会被忽略 →
clone 后 `hub/release/` 不存在 → 第一次发布时脚本因目录缺失失败，
而且报错信息不会指向这里。所以显式加 `!**/.gitkeep`。

### 7.4 通道目录不能靠"路径第一段"定位

最初实现按"URL 里第一段路径"替换通道，对 `https://host/hub/x.json` 成立，
但对 GitHub raw 形式 `.../OWNER/REPO/main/hub/release/manifest.json` 不成立
——那段是 `OWNER`，改了就成了 `.../demo/...` 直接 404。

最后改成"基础地址 + 通道拼接"，从根上消除了这个位置依赖。

---

## 八、验证清单

发布后、上板前，按顺序确认：

| 检查 | 怎么做 | 不对的表现 |
| --- | --- | --- |
| 仓库文件正确 | `git ls-files` 应只有 bin/json/README/.gitkeep | 看到源码或 build 产物 → .gitignore 失效 |
| URL 可访问 | 浏览器直接打开 manifest 的 url，应能下载 bin | 404 → 路径写错 |
| manifest 内容 | `project` 与目标板一致 | 刷完后屏上电流变假 → 混装了 |
| 版本递增 | version > 设备当前版本 | UI 一直显示"已是最新" |
| HTTPS 校时 | 设备时间正确（`timesync_valid()`） | 报"检查失败：网络或服务器"，真实原因是证书未生效 |

最后一条容易踩：`esp-tls` 校验证书有效期读的是**系统时间**。
设备没联网校时时从 1970 起，握手会以「证书未生效」失败，
报错指向证书而真实原因是没校时。固件已用 `components/timesync` 解决，
但排查时仍应先看这一项。
