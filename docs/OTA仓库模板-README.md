# USB Hub OTA 固件仓库

**本仓库只存放可执行固件（.bin）与升级清单（manifest.json），不存放任何源码。**

源码在另一个仓库。这里的内容由 `tools/ota_publish.py` 自动生成，请勿手动修改。

## 目录结构

```
.
├── hub/                    ← 通道：自绘 HUB 主板（正式版）
│   └── release/
│       ├── manifest.json   ← 设备读这个
│       └── usbhub-0.9.0.bin
├── demo/                   ← 通道：OSPTEK 3.02" 演示板
│   └── release/
│       ├── manifest.json
│       └── usbhub_demo-0.9.0.bin
└── README.md
```

## 为什么要分两个通道

两个版本的固件**能力完全不同**：

| | `hub` 通道 | `demo` 通道 |
| --- | --- | --- |
| 目标板 | 自绘 HUB 主板 | OSPTEK 3.02" demo 板 |
| 电流采样 | INA3221 ×2，真实测量 | **无，数据是生成的** |
| 端口管理 | CH637W，真实速率 | **无** |
| 屏上标识 | 显示 USB 速率 | 显示「演示数据」 |

**混装的后果**：把 demo 固件刷到正式板，设备能开机、能滑动、背光亮，
看起来完全正常 —— 但电流全是假的。这类故障排查成本极高。

所以做了三层防护：

1. **本仓库目录分离**：两个通道各有独立 manifest，不会互相覆盖
2. **固件编译期分离**：`project_name` 不同（`usbhub` / `usbhub_demo`）
3. **设备安装前校验**：manifest 的 `project` 字段必须与本机 `project_name`
   一致，否则拒绝安装并提示「固件版本类型不匹配」

发布脚本也会检查第 2 项——拿错 bin 会直接被拒绝发布。

## manifest.json 格式

```json
{
  "version": "0.9.1",
  "url": "https://raw.githubusercontent.com/OWNER/REPO/main/hub/release/usbhub-0.9.1.bin",
  "size": 1774064,
  "notes": "修复 3# 口过流误报",
  "project": "usbhub"
}
```

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `version` | 是 | `主.次.修`，只比较数字。**必须严格大于**设备当前版本才会升级 |
| `url` | 是 | 必须是 HTTPS。GitHub Release 的 URL 也可用（会 302 到 CDN，设备跟得上） |
| `size` | 否 | 固件字节数。服务器有 `Content-Length` 时用不上；chunked 时靠它算进度 |
| `notes` | 否 | 一行说明，屏上最多约 14 个汉字，超长截断 |
| `project` | 建议 | 固件归属。设备会校验，防混装 |

## 设备端地址配置

固件里用的是**路径改写**，不是硬编码完整 URL：

```
基础地址： https://raw.githubusercontent.com/OWNER/REPO/main
hub 板拼成： .../main/hub/release/manifest.json
demo 板拼成：.../main/demo/release/manifest.json
```

改 `CONFIG_OTA_MANIFEST_URL` 时只需保证最后两段是
`<通道>/release/manifest.json`，通道名会被自动纠正成与板型一致
（见 `ota_channel.h`，有 host 单测覆盖）。

## 发布流程

```bash
# 1. 构建对应版本的固件
cd firmware/hub
idf.py build                      # hub 板 → usbhub.bin
# 或
# 打开 CONFIG_BSP_BOARD_OSPTEK=y 后 idf.py build   # demo 板 → usbhub_demo.bin

# 2. 发布（脚本会自动读 project_name 校验、生成 manifest）
python tools/ota_publish.py --repo-dir ../usbhub-ota --channel hub  --notes "修复xx"
python tools/ota_publish.py --repo-dir ../usbhub-ota --channel demo --notes "演示版更新"
python tools/ota_publish.py --repo-dir ../usbhub-ota --channel both --notes "同步更新"

# 3. 推上去
cd ../usbhub-ota
git add -A && git commit -m "release v0.9.1" && git push
```

## 关于 GitHub Release vs raw 文件

两种都能用，差别在于：

| | raw 文件（本方案默认） | GitHub Release |
| --- | --- | --- |
| 地址稳定性 | 分支路径，改分支会变 | 带 tag，长期稳定 |
| 单文件大小限制 | 仓库限制（100MB 单文件） | **2GB** |
| 是否需要额外步骤 | 直接 commit | 要 `gh release create` |
| 下载 | 直接返回 | 302 → CDN |

固件约 1.8MB，远低于两者限制，所以**用 raw 更简单**：一次 commit 就是发布。
将来若要给多个历史版本做归档，可以改用 Release（设备端不用改，`esp_https_ota`
默认跟随 10 次重定向，能吃到 CDN 的 302）。

> ⚠ 分支名变化：默认假设 `main`。若你的默认分支是 `master`，
> 改 `ota_publish.py` 里 `guess_base_url()` 的返回值，或发布时用 `--base-url` 显式指定。

## 版本回退

**OTA 不支持降级**。`ver_cmp()` 只认"新版本大于当前版本"，把 manifest 的
version 改回旧号不会让设备回退。

要回退只有两条路：
- 设备自身启动回滚（新固件连续启动失败，bootloader 自动回旧分区）
- USB 线刷（见源码仓库的 `docs/OTA升级方案.md` §1.3）

## 不要做的事

- ❌ 不要手动改 `manifest.json` —— 用脚本生成，手改容易漏 `project` 或算错 `size`
- ❌ 不要把两个通道的 bin 互相对调 —— 固件会拒绝安装，但你得先排查半天
- ❌ 不要让 `.bin` 经过 gzip 压缩 —— `esp_https_ota` 会拿到错误长度
- ❌ 不要在同一版本号上重复发布不同内容 —— 设备缓存或 CDN 可能导致部分设备拿旧包
