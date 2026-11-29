#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# 生成墨水屏封面和加载图标。/ Generate e-paper covers and the loading icon.
set -eu

cd "$(dirname "$0")/.."
name=$(sed -n 's/^#define UI_BRAND_NAME "\(.*\)"/\1/p' main/ui/ui_kit.h)
font=sdcard/fonts/ChillDuanSansVF.ttf
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

prepare_mark() {
    magick "$1" -background white -alpha remove -alpha off -colorspace Gray \
        -level 4%,96% -fuzz 1% -trim +repage "$2"
}

prepare_mark assets/image/brand-icon.png "$work/icon.png"
prepare_mark assets/image/brand-sleep.png "$work/sleep.png"

for screen in init-loading lock-screen; do
    if [ "$screen" = init-loading ]; then
        magick "$work/icon.png" -resize 286x260 "$work/cover-icon.png"
        mark_y=333
    else
        magick "$work/sleep.png" -resize 330x235 "$work/cover-icon.png"
        mark_y=400
    fi
    magick -size 684x1216 xc:white "$work/cover-icon.png" \
        -gravity north -geometry "+0+${mark_y}" -composite -gravity north -font "$font" \
        -fill black -pointsize 82 -annotate +0+618 "$name" "$work/cover.png"
    if [ "$screen" = init-loading ]; then
        magick "$work/cover.png" -gravity north -font "$font" -fill '#555555' \
            -pointsize 34 -annotate +0+738 '正在启动' "$work/cover.png"
    fi
    magick "$work/cover.png" -colorspace gray "assets/image/$screen.png"
done

magick "$work/icon.png" -resize 60x60 -gravity center -background white \
    -extent 64x64 "$work/small.png"

pack() {
    magick "$1" -colorspace gray -depth 8 gray:- | python3 -c '
import sys

width, height = map(int, sys.argv[1:3])
pixels = sys.stdin.buffer.read()
if len(pixels) != width * height or width % 2:
    raise SystemExit("Unexpected image size")
packed = bytes((left >> 4) | (right & 0xf0) for left, right in zip(pixels[::2], pixels[1::2]))
sys.stdout.buffer.write(packed)
' "$2" "$3" > "$work/image.bin"
    cp "$work/image.bin" "$4"
}

pack assets/image/init-loading.png 684 1216 main/assets/loading_4bpp.bin
pack assets/image/lock-screen.png 684 1216 main/assets/lock_4bpp.bin
pack "$work/small.png" 64 64 main/assets/brand_icon_4bpp.bin
