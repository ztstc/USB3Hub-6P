# DSH HUB work status

`dsh-hub-status` 是一个 **Host-only（无浏览器界面）** 的 DeepSeek Harness 插件。它在局域网内广播 DSH 当前的粗粒度工作状态，让 USB Hub 固件的两个 DeepSeek 余额页显示：

- `DSH 工作中` / `DSH 工作中 N`：至少一个 DSH Agent 处于 `running`
- `DSH 空闲`：插件在线，但没有 Agent 在运行
- `DSH 离线`：6 秒内没有收到插件心跳

## 工作方式

- Host 插件注入 `agents` 服务，根据 `Agent.status === 'running'` 统计活跃 Agent。
- 监听 `agent/status`、`agent/created`、`agent/disposed`，状态变化时立即重发。
- 默认每 1000 ms 向本机所有非回环 IPv4 子网的有向广播地址及 `255.255.255.255` 的 **UDP 19821** 发送 `dsh_status` 心跳。
- 同时监听 UDP 19821；收到 `{"t":"dsh_query","v":1}` 后立刻单播回复当前状态，方便 HUB 开机或重连后快速同步。
- 不监听 HTTP，不修改 DSH 的 UI 或系统提示，不读写会话日志。发送内容只有：`working`、运行中 Agent 数、存活 Agent 数、序号。

协议版本为 1，单行 UTF-8 JSON：

```json
{"t":"dsh_status","v":1,"working":true,"active":1,"live":3,"seq":42}
```

`active` 是 `working` 的计数，`live` 是当前有 Agent 的会话数，`seq` 仅用于调试。

## 使用

在 DeepSeek Harness 的 **Plugins** 页面安装本目录（或由本仓库的开发流程通过 `plugin_manager` 安装）后启用即可，无需填写 Key 或账号。

1. 确保 HUB 已连接 Wi-Fi，并与运行 DSH 的电脑处于同一局域网（不能是开启了 AP 隔离的访客网络）。
2. 插件启用后，HUB 的两个余额页会自动显示 `DSH 工作中` / `DSH 空闲`；关闭 DSH 或停用插件约 6 秒后显示 `DSH 离线`。
3. 若 Windows 防火墙首次询问，请允许 **专用网络** 的 UDP 19821 入站（用于响应 HUB 的发现查询）。即使入站被拦，插件仍会向局域网广播心跳。

## 可调配置

本包的 `cordis.patch.yml` 默认提供：

```yaml
config:
  port: 19821
  intervalMs: 1000
```

`intervalMs` 允许 250–4000 ms。HUB 固件固定监听 19821 并以 6 秒无心跳判离线；修改 `port` 需要同步重新编译固件中的 `DSH_STATUS_UDP_PORT`。心跳过慢会被 HUB 误判离线，因此插件会把 `intervalMs` 限制在 4000 ms 内。

## 隐私与边界

- 仅广播工作状态和计数，不包含会话标题、用户输入、模型输出、工具内容、文件路径或 API Key。
- UDP 状态没有认证；它只影响 HUB 页面上的状态显示，不能控制 HUB、电脑或 DSH。请只在可信局域网使用。
- HUB 必须先收到插件包并运行带 `dsh_status` 组件的固件（0.9.8+）。
