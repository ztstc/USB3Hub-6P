# 硬件资料 / Hardware

这里只公开发布 **本项目自己产出的硬件交付物**：

| 内容 | 路径 |
|---|---|
| BOM / 成本明细（第二代，2026-12-26） | `BOM_2026-12-26第二代.xlsx` |
| PCB 正面预览（已放到 README 素材目录） | `docs/images/hardware/pcb-v2-front.png` |
| 第二代 PCB Gerber | `gerber制造文件/2026-12-25第二代.zip`（本地保留，待确认背面图案版权后再上传） |
| 外壳 STEP（可选，随作者本地整理） | `外壳/`（当前不纳入 Git） |

PCB 设计：USB3.0 六口智能拓展坞 V2，尺寸 90mm × 70mm，M2×4 安装孔。

## 不上传的内容

- `datasheets/`：CH637、CH217A、INA3221、INA226、ESP32 等厂商芯片数据手册 PDF
  （版权归原厂，仓库不转载）
- `netlists/`：原理图导出 `.tel` 网表（按项目要求不直接公开）
- `外壳/`：结构 CAD / 建模素材（体积大，含作者本地原档；本仓库不收录）
- 屏幕供应方提供的 `display-tft-*` demo（版权归供应方，仓库不转载）
- PCB 背面含动漫角色图案（见本地 `gerber制造文件/屏幕截图 2026-12-26 211645.png`），
  权利出处未确认，因此暂不把第二代 Gerber 和背面预览放入公开仓库；确认可替换素材或
  取得许可后再补充（声明见根 `THIRD_PARTY_NOTICES.md`）。

这些路径都写入根 `.gitignore`，避免误提交。

## 实物照片

作者拍摄的实物照片补充在 `docs/images/hardware/`，README 会引用。
