#!/usr/bin/env bash
# 按字号生成字库（需先跑 python make-fonts.py 产出 cs_*.txt）
set -euo pipefail
cd "$(dirname "$0")"

FC=$(command -v lv_font_conv || true)
if [ -z "$FC" ]; then
  echo "找不到 lv_font_conv，请先 npm i -g lv_font_conv" >&2
  exit 1
fi

DIGIT=$(cat cs_digit.txt)
NUMS=$(cat cs_num.txt)
CJK=$(cat cs_cjk.txt)
GBFULL=$(cat cs_gb2312.txt)   # 全中文字库（GB2312 7444 字，用于 SSID 等任意中文）
PORTCJK=$(cat cs_port.txt)   # 端口页 20px 粗体需要的少量中文

# gen <名字> <字号> <西文字体> <字符档> [bpp]
gen() {
  local name=$1 size=$2 latin=$3 kind=$4 bpp=${5:-4}
  local -a args=(--font "C:/Windows/Fonts/$latin")
  case "$kind" in
    digit) args+=(--symbols "$DIGIT") ;;
    num)   args+=(--symbols "$NUMS") ;;
    ascii)   args+=(--range 0x20-0x7F) ;;
    cjk)     args+=(--range 0x20-0x7F --font "C:/Windows/Fonts/Deng.ttf" --symbols "$CJK") ;;
    # 全中文字库：SSID、地名、任意用户输入都可能出现生僻中文，
    # 559 字的"按文案裁剪"字库必然有缺字。12/14px 是正文尺寸，用全量。
    cjkfull) args+=(--range 0x20-0x7F --font "C:/Windows/Fonts/Deng.ttf" --symbols "$GBFULL") ;;
    # 端口页 20px 状态必须用粗体中文：西文是 seguisb(Semibold)，
    # 中文若用 Deng.ttf(Regular) 会比 5G/480M 明显细一档，改用 Dengb.ttf(Bold)
    cjkport) args+=(--range 0x20-0x7F --font "C:/Windows/Fonts/Dengb.ttf" --symbols "$PORTCJK") ;;
  esac
  args+=(--size "$size" --bpp "$bpp" --format lvgl
         -o "fonts/$name.c" --lv-include lvgl.h --no-compress)
  if "$FC" "${args[@]}"; then
    printf '  ok  %-10s %2dpx %-6s %6s KB\n' "$name" "$size" "$kind" \
      "$(du -k "fonts/$name.c" | cut -f1)"
  else
    echo "  FAILED $name" >&2; exit 1
  fi
}

echo "生成字库..."
gen fontl_62 62 segoeuil.ttf digit
gen font_34  34 segoeui.ttf  num
# 配对码：4 位数字，粗体更清楚。只需要数字，体积很小
gen fontb_34 34 seguisb.ttf  digit
gen font_24  24 segoeui.ttf  ascii
gen fontb_24 24 seguisb.ttf  ascii
gen font_20  20 segoeui.ttf  ascii
gen fontb_20 20 seguisb.ttf  cjkport   # 端口页「仅供电/过流」与「5G/480M」同字号
gen fontb_16p 16 seguisb.ttf cjkport   # 端口页 amp 行「空闲/断电」也要粗体中文
gen font_16  16 segoeui.ttf  cjk
gen fontb_16 16 seguisb.ttf  cjk
gen font_14  14 segoeui.ttf  cjk
gen fontb_14 14 seguisb.ttf  cjk
gen font_12  12 segoeui.ttf  cjkfull
gen fontb_12 12 seguisb.ttf  cjkfull

# 给 14/16/20/24px 挂 12px 全量字库作为 fallback：
# 生僻字退回 12px 而不是方框，不需要把大字号也做成全字库（省约 3.2MB）。
python patch_font_fallback.py

echo "完成。重新编译前记得 cmake -B build .（文件列表变了）"
