"""Assemble the install site from the exact binaries in a published Glint release."""
import argparse
import hashlib
import json
import re
import shutil
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL_SHA256 = "2fec38259eaeb65aacfac87806625c2da6d2296da59c6dfaee7debba9f63f6b9"
# 更换分区表前须复核升级是否保留用户数据。/ Review upgrade compatibility before changing this layout.
PARTITION_SHA256 = "205e21ddff471bce79c29a846bd04a48854cb42d406c784405d4c8e3ec1e6061"

# 固定型号和分区边界，禁止覆盖设置或书籍。/ Enforce model and partition boundaries.
LAYOUT = [
    (0, 0x8000, "bootloader/bootloader.bin"),
    (0x8000, 0x9000, "partition_table/partition-table.bin"),
    (0x10000, 0x410000, "Read_Pico.bin"),
]


def load_parts(archive):
    flags, *rows = archive.read("flash_args").decode("ascii").splitlines()
    tokens = flags.split()
    if len(tokens) != 6 or dict(zip(tokens[::2], tokens[1::2])) != {
        "--flash-mode": "dio", "--flash-freq": "80m", "--flash-size": "16MB"
    }:
        raise ValueError("Unexpected flash settings")
    pairs = [(int(offset, 0), name) for offset, name in (row.split() for row in rows if row.strip())]
    if pairs != [(offset, name) for offset, _, name in LAYOUT]:
        raise ValueError("Unexpected flash_args layout")
    for offset, end, name in LAYOUT:
        data = archive.read(name)
        if not data or len(data) % 4 or offset + len(data) > end:
            raise ValueError(f"Image outside its partition: {name}")
        if offset == 0x8000 and hashlib.sha256(data).hexdigest() != PARTITION_SHA256:
            raise ValueError("Unexpected Read Pico partition table")
        if offset in (0, 0x10000):
            if data[:1] != b"\xe9" or data[2:4] != b"\x02\x4f" or data[12:14] != b"\x09\0":
                raise ValueError(f"Expected ESP32-S3 DIO 80 MHz 16 MB header: {name}")
        yield offset, name, data


def build(args):
    if not re.fullmatch(r"v\d+\.\d+\.\d+", args.tag):
        raise ValueError("Expected a stable release tag")
    if hashlib.sha256(args.esptool.read_bytes()).hexdigest() != TOOL_SHA256:
        raise ValueError("Unexpected esptool-js package digest")
    target = args.output
    target.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ROOT / "web/install", target, dirs_exist_ok=True)
    index = target / "index.html"
    instructions = "在「传书配网」连上无线网，再到「设置 → 字体」下载完整中文字库。"
    if args.tag == "v0.1.0":
        instructions = (
            '<a href="https://github.com/xiixiixixi/glint-reader/releases/download/v0.1.0/Glint-fonts.zip">'
            '下载中文字体包</a>，解压后将 fonts（字体）文件夹放到存储卡根目录。'
        )
    html = index.read_text(encoding="utf-8")
    index.write_text(html.replace("{{VERSION}}", args.tag).replace("{{FONT_INSTRUCTIONS}}", instructions),
                     encoding="utf-8")
    vendor = target / "vendor"
    vendor.mkdir(exist_ok=True)
    with tarfile.open(args.esptool) as tool:
        for src, dest in [("package/bundle.js", "esptool.js"), ("package/LICENSE", "LICENSE.txt")]:
            with tool.extractfile(src) as member:
                (vendor / dest).write_bytes(member.read())
    source_font = ROOT / "sdcard/fonts"
    fonts = target / "fonts"
    fonts.mkdir(exist_ok=True)
    for name in ("ChillDuanSansVF.ttf", "OFL.txt"):
        shutil.copyfile(source_font / name, fonts / name)
    firmware = target / "firmware" / args.tag
    firmware.mkdir(parents=True, exist_ok=True)
    parts = []
    with zipfile.ZipFile(args.firmware) as archive:
        for offset, name, data in load_parts(archive):
            path = firmware / Path(name).name
            path.write_bytes(data)
            parts.append({
                "offset": offset, "path": path.relative_to(target).as_posix(),
                "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                "md5": hashlib.md5(data, usedforsecurity=False).hexdigest(),
            })
    manifest = {"version": args.tag, "chipFamily": "ESP32-S3", "parts": parts}
    manifest_json = json.dumps(manifest, indent=2) + "\n"
    (target / "manifest.json").write_text(manifest_json, encoding="utf-8")
    (firmware / "manifest.json").write_text(manifest_json, encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--firmware", type=Path, required=True, help="The released Glint-reader.zip")
    parser.add_argument("--esptool", type=Path, required=True, help="Official esptool-js 0.7.1 npm tarball")
    parser.add_argument("--output", type=Path, required=True)
    build(parser.parse_args())
