# 硬件资料 / Hardware

这里只公开发布 **本项目自己产出的硬件交付物**：

| 内容 | 路径 |
|---|---|
| BOM / 成本明细（第二代设计，2026-12-26） | `BOM_2026-12-26第二代.xlsx` |
| 第一代 PCB 正/背面预览（README 素材） | `assets/images/hardware/pcb-gen1-front.png`、`pcb-gen1-back.png` |
| 第二代 PCB Gerber（打样中，尚未量产） | `gerber制造文件/2026-12-25第二代.zip` |
| 外壳 STEP（整机外形） | `外壳/外壳1.STEP`、`外壳/外壳2.STEP` |
| 外壳建模原档（STEP + SolidWorks） | `外壳/建模素材/PCB.step`、`PCB1.SLDPRT`、`装配体.SLDASM` |

PCB 设计：USB3.0 六口智能拓展坞，尺寸 90mm × 70mm，M2×4 安装孔。

显示屏幕：**YDP302BT003-V1A**，3.02 英寸 170×560 触摸横屏，AXS15231E，QSPI 40MHz；厂商资料：
<https://github.com/osptek/display-tft-3.02inch-170x560/tree/main/versions/YDP302BT003-V1A>。

**版本说明：当前 README 的实拍照片与 PCB 预览都是第一代样机；第二代硬件仍在打样中，
仓库中的 `2026-12-25第二代.zip` 是第二代设计 Gerber，不是已验证成品。**

第一代样机已知硬件问题：

1. BC1.2 无法触发，USB-C 输出功率被限制。
2. CH637X 极低概率发生 I2C 死机；RESET 未引出到 ESP32，主控无法复位 CH637X。
3. 屏幕 QSPI 80MHz 会花屏，当前固件锁定 40MHz。

## 不上传的内容

- `datasheets/`：CH637X、CH217A、INA3221、INA226、ESP32 等厂商芯片数据手册 PDF
  （版权归原厂，仓库不转载）
- `netlists/`：原理图导出 `.tel` 网表（按项目要求不直接公开）
- 屏幕供应方提供的 `display-tft-*` demo（版权归供应方，仓库不转载）

这些路径都写入根 `.gitignore`，避免误提交。

外壳 CAD 原档较大（`PCB1.SLDPRT` 约 88.6MB、`PCB.step` 约 52.5MB、`装配体.SLDASM` 约 22.3MB），
均已按原文件直接放入 `外壳/` 公开，仓库总大小会相应增加；建议 `git clone` 时确保网络稳定。

## 素材声明

PCB 背面含动漫角色图案，作者同意随第二代 Gerber 一起公开发布；该图案来源/授权
不明确，与鲸鱼图像等素材一样适用根 [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)
中的权利声明。

## 实物照片

作者实拍已压缩放入 `assets/images/hardware/`（硬件正面/背面/两侧/拆解/连接设备），
README 已引用。
