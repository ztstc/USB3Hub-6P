# USB3.0 网表审查（2026-12-12）

审查文件：`Netlist_Schematic1_2026-12-12.tel`  
`Netlist_Schematic1_2026-12-12_1.tel` 的 USB3.0 部分没有变化，本结论同样适用。
HUB：CH637X（U1）
连接器：USB1/USB2/USB4/USB5/USB6 为 USB3.0 A 型；USB3 为 Type-C 下行；USB_IN 为 Type-C 上行。

## 1. 结论

**TX/RX 方向整体是对的，A/B 对调也没问题。**

CH637X 手册明确写了：

> TX+/TX− 或 TX−/TX+（自动识别交叉）
> RX+/RX− 或 RX−/RX+（自动识别交叉）

也就是说，**同一对差分线里的 A/B（P/N）可以交换**，芯片会自动纠正。  
但不能把 **TX 对和 RX 对整对互换**，也不能把一对线拆到两个端口。

我逐口对了当前网表：**没有发现 TX/RX 整对反接**。

## 2. 逐口方向核对

### A 型口

以 USB4 为例：

```text
U1.33/32 (P4 TX) -> C55/C56 -> USB4.8/9 (TX-/TX+)
USB4.5/6 (RX-/RX+) -> U1.36/35 (P4 RX)
```

符合“HUB TX → 连接器 TX，连接器 RX → HUB RX”。

| 端口 | HUB TX → 连接器 TX | 连接器 RX → HUB RX | AC 电容 |
|---|---|---|---|
| P1 | U1.58/57 → C51/C52 → USB1.8/9 | USB1.5/6 → U1.61/60 | C51/C52 |
| P2 | U1.51/50 → C53/C54 → USB2.8/9 | USB2.5/6 → U1.54/53 | C53/C54 |
| P4 | U1.33/32 → C55/C56 → USB4.8/9 | USB4.5/6 → U1.36/35 | C55/C56 |
| P5 | U1.25/26 → C58/C57 → USB5.9/8 | USB5.6/5 → U1.29/28 | C57/C58 |
| P6 | U1.77/76 → C59/C60 → USB6.8/9 | USB6.5/6 → U1.80/79 | C59/C60 |

A 口 TX 都落在 8/9，RX 都落在 5/6；P/N 顺序有的 A/B 反过来，但 CH637X 会自动纠正。

### Type-C 下行 P3

```text
P3_SS:
  HUB TX  U1.40/39 -> C35/C34 -> USB3.A2/A3   (SSTXp1/SSTXn1)
  HUB RX  U1.42/41 <- USB3.B10/B11            (SSRXn1/SSRXp1)

P3C_SS:
  HUB TX  U1.47/46 -> C32/C33 -> USB3.B2/B3   (SSTXp2/SSTXn2)
  HUB RX  U1.44/43 <- USB3.A11/A10            (SSRXp2/SSRXn2)
```

A2/A3 和 B2/B3 是 Type-C 两面的 TX，B10/B11 和 A10/A11 是两面的 RX，映射正确。  
P3_CC1/2 接 USB3.A5/B5，也正确。

### Type-C 上行 USB_IN

```text
UP_SS:
  HUB TX  U1.63/62 -> C19/C20 -> USB_IN.A3/A2
  HUB RX  U1.65/66 <- USB_IN.B11/B10

UPC_SS:
  HUB TX  U1.70/69 -> C17/C18 -> USB_IN.B2/B3
  HUB RX  U1.68/67 <- USB_IN.A11/A10
```

同样符合正反插两面的 TX/RX 方向。

## 3. AC 耦合和 ESD 检查

### AC 耦合

所有 AC 电容都只在 **TX** 上：

- 上行：C17/C18（UPC TX）、C19/C20（UP TX）
- P3：C34/C35（P3 TX）、C32/C33（P3C TX）
- P4/P5/P6：C55/C56、C57/C58、C59/C60
- P1/P2：C51/C52、C53/C54

RX 侧没有串联电容，符合 USB3.0 常规做法。  
容值都是 100nF，在 USB3 的 75~265nF 范围内。

### ESD

- P1：U12；P2：U13；P3：U20/U21；P4：U7；P5：U9；P6：U10；上行：U8/U11
- 每对差分线都落在 TPD4EUSB30 的同一通道对（1/10、2/9、4/7、5/6），没有跨通道
- ESD 的 GND 引脚 3/8 都进 GND

这一块也是对的。

## 4. 发现的问题

### 4.1 USB3.0 A 型连接器的 EGND 没进 GND

网表里 USB1/USB2/USB4/USB5/USB6 都有：

```text
EGND 0
```

但 GND 网络只列了：

```text
USB1.4 USB1.7 USB1.10 USB1.11
USB2.4 USB2.7 USB2.10 USB2.11
USB4.4 USB4.7 USB4.10 USB4.11
...
```

**没有 USBx.0（EGND）**。  
如果封装里 EGND 是外壳/屏蔽脚，现在等于悬空。

建议：

- 机壳地独立：EGND 通过 **1MΩ || 4.7nF** 接 GND；
- 没有独立机壳地：EGND 直接接 GND；
- 至少不要悬空，否则 ESD/EMI 和热插拔共模会变差。

### 4.2 P3 的 CC 电阻

当前 P3 是 Type-C，P3_CC1/2 直接接 USB3.A5/B5，没有 5.1k 下拉。  
Type-C 模式下由 CH637X 自己处理，没问题。

但如果以后把 P3 改成 A 型口，按手册：

- 用 `P3_SS_*`：P3_CC2 通过 5.1k 接地；
- 用 `P3C_SS_*`：P3_CC1 通过 5.1k 接地。

现在不用改，只是提醒。

### 4.3 TX/RX 整对交换才是错的

A/B 对调可以，但下面这种不行：

```text
HUB TX 接到连接器 RX
连接器 TX 接到 HUB RX
```

当前网表没有这个问题。

## 5. 建议

1. **A/B 对调不用改**，CH637X 会自动纠正；
2. 把 USB1/2/4/5/6 的 **EGND** 接到机壳地/GND；
3. 检查 P3/P3C 的 100nF 电容是否靠近连接器/ HUB，差分对是否等长；
4. 检查 USB3.0 A 口差分对阻抗 90Ω、USB2 90Ω；
5. 如果之后出现单个口不识别，优先查该口的 **TX/RX 整对是否接反**，而不是 A/B。

> 总结：**USB3.0 方向没大问题，A/B 交换在当前 CH637X 方案里是允许的；真正要补的是连接器外壳 EGND。**
