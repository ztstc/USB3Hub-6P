# Third-party assets / 第三方素材说明

本项目代码与文档采用 MIT License（见 [LICENSE](LICENSE)）。以下素材的版权/许可
**不属于 MIT License 范围**，其权利归原权利人所有：

## 鲸鱼图像素材

- `firmware/hub/components/ui/src/whale_img.c`（由鲸鱼源码图片转换得到的 LVGL
  图片数组，嵌入在固件中）
- `assets/images/readme/hub-page8.png` 等 README 截图中显示出的鲸鱼图像

该鲸鱼素材的来源与授权状态不明确，本项目不对其主张任何权利，也不以 MIT
许可证对其再许可。若权利人提出异议，我们会按下方声明处理。

## PCB 背面角色图案与 Gerber

- `assets/images/hardware/pcb-gen1-back.png`（第一代 PCB 背面预览）
- `hardware/gerber制造文件/2026-12-25第二代.zip`（含背面角色图案的第二代 Gerber）

PCB 背面的角色图案同样不是本项目原创，来源与授权状态不明确，不属于 MIT
许可证范围；作者要求将其随硬件产物公开发布，适用与下方相同的权利声明：
如权利人提出异议，我们会立即替换或移除相关素材/交付物。

## 其他第三方资产

- LVGL、ESP-IDF、Rust crates、Tauri 等依赖分别遵循各自上游许可证（构建时由
  包管理器拉取，本仓库不转载其全部源码）。
- 界面文字使用由 Windows 系统字体（等线/微软雅黑/Segoe UI 等）转换的位图字库；
  相关上游字体版权归其权利人。
- 芯片数据手册、厂商网表、屏幕供应方例程不包含在本仓库中。

## 权利声明

如果你认为 ztstc/USB3Hub-6P/ 中有素材侵犯了你的权利，请在本仓库开一条 issue，说明文件名与依据，我们会在核实后立即替换或移除，不附加其它条件。我们也欢迎直接提供可自由再分发的替代素材。
