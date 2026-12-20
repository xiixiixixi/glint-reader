#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# 生成墨水屏封面和加载图标。/ Generate e-paper covers and the loading icon.
set -eu

cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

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
pack assets/image/brand-icon.png 64 64 main/assets/brand_icon_4bpp.bin
