# LVGL 无头渲染器（560×170，V0.12）

不在开发板上跑，也能确认 LVGL 版式：把界面渲染到内存，导出 PPM，再转 PNG。
HTML 原型是 `docs/ui-prototype.html`（V12），能力对账基准是 `docs/GUI与硬件功能对齐.md`。

## 怎么跑

```bash
cd sim
cmake -G Ninja -B build .
ninja -C build
./build/sim.exe                 # 全量：27 帧（23 页/状态 + 3 帧开机进度 + 4 帧分页 shell）
./build/sim.exe wave            # 只渲染一页（调试时快）
./build/sim.exe wifi-scan       # 只渲染扫描网络页
./build/sim.exe wifi-prov       # 只渲染手机配网引导页
./build/sim.exe wake            # 图片按钮 + lv_arc 进度 0% / 50% / 100%
./build/sim.exe swipe           # 手机桌面式分页 4 帧（状态栏常驻、内容层平移）
```

渲染产物是 `out/*.ppm`（P6，560×170）。转 PNG（放大 2 倍，方便看细节）：

```bash
for n in ports idle wave perf wol settings lang wifi wifi-scan wifi-prov \
         weather city bright portpower about \
         update-latest update-avail update-dl update-fail fault \
         wake-0 wake-50 wake-done \
         swipe-idle swipe-mid swipe-p1 swipe-p3; do
  ffmpeg -y -loglevel error -i out/$n.ppm -vf "scale=1120:340:flags=neighbor" out/$n.png
done
```

拼图与 HTML↔LVGL 对比图（`cmp-v12-*.png` 是上 HTML、下 LVGL）：

```bash
# 长按进度三态横向拼图
ffmpeg -y -loglevel error -i out/wake-0.png -i out/wake-50.png -i out/wake-done.png \
  -filter_complex "[0:v][1:v][2:v]hstack=inputs=3" out/wake-strip.png
# 分页 shell 四帧纵向拼图
ffmpeg -y -loglevel error -i out/swipe-idle.png -i out/swipe-mid.png \
  -i out/swipe-p1.png -i out/swipe-p3.png \
  -filter_complex "[0:v][1:v][2:v][3:v]vstack=inputs=4" out/swipe-strip.png
# 单页对比
ffmpeg -y -loglevel error -i ../docs/shots/v12-p1.png -i out/ports.png \
  -filter_complex "[0:v][1:v]vstack" out/cmp-v12-ports.png
```

> `hstack` / `vstack` 超过 2 路输入必须显式写 `inputs=N`，否则报
> `More input link labels specified ... than it has inputs`。
> 本机 ffmpeg 若不在 PATH，可用
> `C:/Users/zhengtuo/AppData/Local/Microsoft/WinGet/Packages/Gyan.FFmpeg_*/ffmpeg-*/bin/ffmpeg`。

## 页面清单（27 帧）

| 组 | id | 说明 |
| --- | --- | --- |
| 主分页 | `ports` | P1 端口总览（默认页）；中文状态与速率统一 20px 粗体 |
| | `idle` | P0 待机（无状态条、无页码点、**无按钮**）；V0.13 去掉开机按钮，只显示时钟/天气/WiFi+功率 |
| | `wave` | P2 波形：电流主轴 + 电压副轴 + 曲线下半透明绿色面积填充 |
| | `perf` | P3 主机性能：**只读 4 指标**，无睡眠/重启/关机入口（M6 未落地） |
| | `wol` | P4 远程开机：主机卡 + 图片按钮 + 长按进度；**V0.13 起是唯一唤醒入口** |
| | `settings` | P5 设置（6 个入口） |
| 设置子页 | `lang` | 语言（简中 / English） |
| | `wifi` | WiFi 状态 + 扫描网络 / 手机配网 / 忘记网络 三入口 |
| | `wifi-scan` | AP 列表（SSID / WPA2 / 信号格 / RSSI / 选中高亮） |
| | `wifi-prov` | `192.168.4.1` 地址卡 + 三步流程 + 等待状态；**单列布局、不放二维码、底部无按钮**（返回走头部 ←） |
| | `weather` / `city` | 天气位置、省→市两级选城市 |
| | `portpower` | 端口供电（6 个开关 + 策略） |
| | `bright` | 显示与亮度（8 段滑块） |
| | `about` | 关于 + 固件更新入口 |
| | `update-latest` / `update-avail` / `update-dl` / `update-fail` | OTA 四状态，共用一张 532×72 卡 |
| 故障 | `fault` | 故障详情 + 最近事件 |
| 开机进度 | `wake-0` / `wake-50` / `wake-done` | 图片按钮 + 连续进度环三态，`wake-strip.png` 为拼图 |
| 分页 shell | `swipe-idle` / `swipe-mid` / `swipe-p1` / `swipe-p3` | 状态栏常驻 + 内容层整页平移 + 吸附，`swipe-strip.png` 为总览 |

> `out/*.ppm` 目录里可能残留历史帧（如旧理解的 `slide-mid.ppm`）。当前 `sim.exe` 实际产出 **27 帧**，文档一律以此为准。

## 依赖

| 项 | 说明 |
| --- | --- |
| LVGL | `D:/ESP/myLibs/lvgl9.2.2/lvgl`（`CMakeLists.txt` 里改 `LVGL_DIR`） |
| 编译器 | gcc 13.2（Strawberry Perl 自带）/ cmake / ninja |
| 字库 | `fonts/*.c`，由 `lv_font_conv` 从 Windows 字体生成 |
| 图片资源 | `wake_img.c/.h`，由 `make_wake_img.py` 生成（无需 PIL，手写 PNG 编码） |
| PPM→PNG | ffmpeg |
| `lv_conf.h` | 必须开 `LV_USE_ARC` / `LV_USE_BAR` / `LV_USE_IMAGE` / `LV_USE_IMAGEBUTTON` |

## 字库是怎么来的

**不要给每个字号都打包全部汉字，也不要把源码注释里的汉字打进去。**
字形数据 ≈ `字数 × (字号² × bpp / 8)`，62px 塞 351 个汉字就是 700 KB，而它只用来显示 `23:14`。

完整链路（**改任何文案后必须全跑一遍**，否则新字渲染成方框）：

```bash
python extract_symbols.py    # 剥离注释后取非 ASCII 字符 -> symbols.txt
python make-fonts.py         # 按字号拆字符集 -> cs_digit/cs_num/cs_cjk/cs_port.txt + 体积预估
./make-fonts.sh              # 调 lv_font_conv 真正生成 fonts/*.c
cmake -G Ninja -B build .    # file(GLOB) 收集新字体，必须重新 configure
ninja -C build
./build/sim.exe
```

字符集分五档：

| 档 | 给谁 | 内容 |
| --- | --- | --- |
| `digit` | `fontl_62` 待机时钟 | `0-9 :` |
| `num` | `font_34` 温度 | `0-9 ° - . %` |
| `ascii` | 20/24px 数字与单位 | `0x20-0x7F` |
| `cjkport` | **`fontb_20` / `fontb_16p` 端口状态** | ASCII + `仅供电过流已关闭空闲断电—`（13 个），中文用 **`Dengb.ttf` 粗体**，与西文 Semibold 对齐 |
| `cjk` | 12/14/16px 中文 | ASCII + 355 汉字 |

**V0.13 口径**：`extract_symbols.py` 先剥离 C 块/行注释、HTML 注释、CSS/JS 注释再取字符。源码全文有 677 个非 ASCII，其中 **322 个（约 48%）只在注释里**（`← § ≈ ├─` 等画结构树的符号与实现说明），永远不渲染；剔除后剩 355 个（配网页新增「填」等 2 字）。剥离原则是"宁可多留、不能少留"。

13 套字库编译后 `text` 段合计 **279.9 KB**，`sim.exe text` = 944,504 B。看真实占用用：

```bash
size build/CMakeFiles/sim.dir/fonts/fontb_20.c.obj
#   text   data   bss   dec   hex  filename
#   9040      0     0  9040  2350  ...
```

**`$1`（text）才是只读字形数据**；用 `$3`（bss）会算出 `0.0 KB`。`fonts/*.c` 源码是十六进制字面量的文本，**不是 flash 占用**。另外 build 目录里可能残留 5 个过期 `.obj`（`font_18/48/62`、`fontb_34/62`），统计时按 `fonts/*.c` 对应的 obj 逐个累加，别用 `*.c.obj` 通配。

> `fontb_20` 不再是纯 ASCII：`仅供电`/`过流` 与 `5G`/`480M` 同为 20px 粗体。但**只补 13 个端口中文**，其余 20/24px 仍是纯 ASCII，中文沿用 12/14/16px。
>
> **V0.13 补字重**：`cjkport` 的中文由 `Deng.ttf`（Regular）换成 **`Dengb.ttf`（等线 Bold）**，否则中文比 `seguisb.ttf` 的西文细一档。新增 `fontb_16p`（16px `cjkport`）给端口 amp 行，`空闲`/`断电` 也与同行 `0.15A` 同为粗体。

## 图片按钮资源

```bash
python make_wake_img.py      # 生成 docs/assets/wake_*.png、sim/wake_img.c/.h
                             # 并把 base64 内嵌到 HTML 的 <script id="wake-assets">
```

72×72 RGB565 三态：`normal`（琥珀待机）/ `press`（按下高亮）/ `on`（绿色已唤醒）。4×4 超采样抗锯齿；**四角填不透明 `C_BG`**，避开 ARGB 字节序与 alpha 混合坑。

## 必须知道的坑

1. **`lv_line_set_points()` 只存指针，不复制点数组。** 用 `static` 数组做 helper 时，同一函数被调多次会共用一块内存，所有线都画到最后一次的位置。症状：6 个箭头只剩 1 个、4 条分隔线只剩 1 条。正确写法见 `polyline()`：每条线 `lv_malloc` 一份，`LV_EVENT_DELETE` 里 `lv_free`。
2. **`lv_chart` 默认会画数据点。** 60 点的折线必须把 `LV_PART_INDICATOR` 宽高设为 0，否则线上全是小方块。
3. **`lv_chart_set_div_line_count(c, N, 0)` 画的是 N 条线（含上下边界）。** 要 25/50/75% 三条可见网格必须传 5。
4. **波形面积填充不能用 `lv_draw_triangle()`。** 每对点画两个三角形，相邻三角形共享边半透明叠加会出现梳齿。正确做法是 `LV_EVENT_DRAW_MAIN` 里逐 1px 列 `lv_draw_rect()` 填到基线，`bg_opa=24`（≈9%），上边界用相邻两点线性插值。
5. **进度环必须在 `lv_imagebutton` 之后创建（Z 序在上）。** 72×72 方形图片四角不透明底色到中心约 50.9px > 环半径 42px，环在图片下层会被四角各切掉一段，看起来像"断裂的多段弧"。曾误判为 `lv_arc` 象限切段，排查了很久。可见环由透明对象的 `LV_EVENT_DRAW_MAIN` 逐点 `lv_draw_rect()` 画，`lv_arc` 只作 `lv_arc_get_value()` 的状态源。
6. **`snprintf` 格式串里不能出现裸 `%`。** CSS 的 `width:100%;` 拼进格式串会被当成转换符，触发 `-Werror=format`；把 HTML 头做成 `static const char *const PAGE_HEAD`，用 `%s` 传入。缓冲区也要够大（PAGE_HEAD 约 596 B，512 B 会截断）。

## 与 HTML 原型对照

`docs/ui-prototype.html` 支持深链：`#p0`~`#p5` 直达主页面、`#sub=wifi` 直达子页、`#wifiv=status|scan|prov|phone|result` 切 WiFi 视图、`#update=avail` 切 OTA 状态，任意加 `,shot,s1` 进 1:1 截图模式。**`pN` 必须用逗号分隔**（`#p4,shot` 正确，`#p4&shot` 无效且会落到端口页）。

V13 基准截图在 `docs/shots/v13-*.png`；对比图 `out/cmp-v13-{idle,ports,wifi,wifi-scan,wifi-prov}.png` 是上 HTML、下 LVGL 的 vstack（V12 图保留作历史对照）。

> **分页滑动**：HTML 原型是单页基准图，没有翻页 shell。状态栏常驻 + 内容层整页平移的版式以 `out/swipe-strip.png` 为准（由真实 LVGL 对象树生成，不是图片拼接）。

## 与真机的差异

| 项 | 模拟器 | 真机 |
| --- | --- | --- |
| 字体渲染 | 4bpp 抗锯齿，桌面字体 | 同一套 `lv_font_conv` 产物 |
| 颜色 | RGB565 | 面板 6bit/通道，渐变会有色带（本设计不用渐变） |
| 刷新 | 一次性 `lv_refr_now` 导出 | QSPI 40MHz + TE 同步，局部刷新 |
| 触摸 | 无 | AXS15231E 原生 560×170 |
| 内存 | 页面全建不销毁 | 进页创建、离页销毁；分页用 3 页窗口 |
| 数据 | 硬编码演示值 | 接 `bsp_board_state()` / `ota_get_info()` / `netwifi_*()` / `wol_*()` / **`hostlink_state()`** |

> **重要**：模拟器里的 `i7-13700` / `RTX 4070` / 天气 / 时钟 / WOL 回执全是演示数据。当前固件有 BSP + `netwifi` + `wol` + `ota` + **`hostlink`**（USB CDC 上位机通道），但仍**没有 `components/ui/`**，所以没有任何一个页面接上真实数据。逐项对账见 `docs/GUI与硬件功能对齐.md`。
>
> **上位机（V0.14）**：性能页 4 指标在真机上应读 `hostlink_state()`（PC 端 `host/usbhub_agent.py` 每 1s 通过 USB-Serial-JTAG 推一帧 `metrics`），主机在线态读 `hostlink_is_online()`（SOF + 6s 心跳）。配网 SSID/密码/开机 MAC 既可在手机配网页填，也可由上位机用 `cfg` 帧下发；开机 MAC 还会由 `hello.mac` 自动登记。协议见 `docs/上位机协议规范.md`。**注意**：`CONFIG_ESP_CONSOLE_SECONDARY_NONE=y` 必须保持，次 console 若开在 USJ 上，`ESP_LOG` 会混进 NDJSON 字节流。
>
> `PROV_AP_SSID = "USBHub-3F2A"` 也是示例值：`3F2A` 对应一块模拟 WiFi STA MAC `A4:83:E7:2C:3F:2A` 的末两字节。真机由固件 `netwifi_get_ap_ssid()` 读 eFuse MAC 派生 `USBHub-XXXX`，GUI 必须显示该 API 返回值，不能写死（见 `firmware/hub/components/netwifi/`）。

## 文件

| 文件 | 内容 |
| --- | --- |
| `main.c` | 23 个页面/状态 + 图片按钮 + 分页 shell 的 LVGL 构建与导出 |
| `lv_conf.h` | 最小配置（16bit 色深、无 OS、ARC/IMAGEBUTTON 已开） |
| `fonts/` | 13 套生成的位图字体 |
| `symbols.txt` / `cs_*.txt` | 字库字符集（剥离注释后） |
| `extract_symbols.py` / `make-fonts.py` / `make-fonts.sh` | 字库生成链路 |
| `make_wake_img.py` / `wake_img.c/.h` | 开机图片按钮资源 |
| `out/` | 渲染输出（`*.ppm`、`*.png`、`cmp-v12-*.png`、`wake-strip.png`、`swipe-strip.png`） |
