"""Assemble the install site from the exact binaries in a published Glint release."""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import tarfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL_SHA256 = "2fec38259eaeb65aacfac87806625c2da6d2296da59c6dfaee7debba9f63f6b9"
# 更换分区表前须复核升级是否保留用户数据。/ Review upgrade compatibility before changing this layout.
FACTORY_TABLE_SHA256 = "205e21ddff471bce79c29a846bd04a48854cb42d406c784405d4c8e3ec1e6061"
OTA_TABLE_SHA256 = "edba9d92e5fc51c706c12f4b4a5d5d23728ba8fb0fbc00be654f1eccef404bda"
TABLE_FILE = "partition_table/partition-table.bin"
APP_FILE = "Read_Pico.bin"
OTA_SELECTOR = "ota_data_initial.bin"

# 固定型号和分区边界，禁止覆盖设置或书籍。/ Enforce model and partition boundaries.
FACTORY_LAYOUT = [
    (0, 0x8000, "bootloader/bootloader.bin"),
    (0x8000, 0x9000, TABLE_FILE),
    (0x10000, 0x410000, APP_FILE),
]
OTA_LAYOUT = FACTORY_LAYOUT + [(0xD10000, 0xD12000, OTA_SELECTOR)]


def load_parts(archive, tag):
    table = hashlib.sha256(archive.read(TABLE_FILE)).hexdigest()
    if table == OTA_TABLE_SHA256:
        layout = OTA_LAYOUT
    elif table == FACTORY_TABLE_SHA256 and tag in ("v0.1.0", "v0.2.0", "v0.2.1"):
        layout = FACTORY_LAYOUT
    else:
        raise ValueError("Unexpected partition table for this release")
    flags, *rows = archive.read("flash_args").decode("ascii").splitlines()
    tokens = flags.split()
    if len(tokens) != 6 or dict(zip(tokens[::2], tokens[1::2])) != {
        "--flash-mode": "dio", "--flash-freq": "80m", "--flash-size": "16MB"
    }:
        raise ValueError("Unexpected flash settings")
    pairs = [(int(offset, 0), name) for offset, name in (row.split() for row in rows if row.strip())]
    if sorted(pairs) != [(offset, name) for offset, _, name in layout]:
        raise ValueError("Unexpected flash_args layout")
    for offset, end, name in layout:
        data = archive.read(name)
        if not data or len(data) % 4 or offset + len(data) > end:
            raise ValueError(f"Image outside its partition: {name}")
        if offset in (0, 0x10000):
            if data[:1] != b"\xe9" or data[2:4] != b"\x02\x4f" or data[12:14] != b"\x09\0":
                raise ValueError(f"Expected ESP32-S3 DIO 80 MHz 16 MB header: {name}")
        if name == APP_FILE:
            # 从镜像读取实际产品和版本，防止只改发布标签却分发旧固件。
            # Match the embedded product and version so a retagged old binary cannot be advertised.
            # 首版镜像记录的是编译标识，仅认可原版应用文件。 / The first release predates version tags.
            version = data[48:80].split(b"\0", 1)[0]
            if tag == "v0.1.0":
                original = "98596ffc5d341106644fd6740210bc6f1cd752f395324fc980dd344043a22477"
                if hashlib.sha256(data).hexdigest() != original:
                    raise ValueError("Unexpected v0.1.0 image")
                version = tag.encode("ascii")
            if (data[32:36] != bytes.fromhex("3254cdab")
                    or version != tag.encode("ascii")
                    or data[80:112].split(b"\0", 1)[0] != b"Read_Pico"):
                raise ValueError("Firmware project or embedded version does not match this release")
            if data[23] != 1 or hashlib.sha256(data[:-32]).digest() != data[-32:]:
                raise ValueError("Firmware embedded image digest does not match")
        if name == OTA_SELECTOR and data != b"\xff" * (end - offset):
            raise ValueError("Expected two erased OTA selector sectors")
        yield offset, name, data


def release_key(tag):
    if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", tag):
        raise ValueError("Expected a stable release tag")
    return tuple(map(int, tag[1:].split(".")))


def released_archives(latest):
    # 仅使用当前仓库正式发布的安装包。/ Use only published stable assets in this repository.
    listing = subprocess.check_output([
        "gh", "api", "--paginate", "repos/{owner}/{repo}/releases",
        "--jq", '.[] | select(.draft == false and .prerelease == false) | '
                '.tag_name as $tag | .assets[] | select(.name == "Glint-reader.zip") | '
                '[$tag, .digest] | @tsv',
    ], text=True)
    versions = {}
    for entry in listing.splitlines():
        tag, digest = entry.split("\t")
        if not re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", tag) or release_key(tag) >= release_key(latest):
            continue
        if not re.fullmatch(r"sha256:[0-9a-f]{64}", digest) or tag in versions:
            raise ValueError(f"Unverified release metadata for {tag}")
        versions[tag] = digest
    for tag in sorted(versions, key=release_key, reverse=True):
        data = subprocess.check_output([
            "gh", "release", "download", tag, "--pattern", "Glint-reader.zip", "--output", "-",
        ])
        if "sha256:" + hashlib.sha256(data).hexdigest() != versions[tag]:
            raise ValueError(f"Unexpected firmware archive for {tag}")
        yield tag, io.BytesIO(data)


def write_firmware(target, tag, package):
    firmware = target / "firmware" / tag
    firmware.mkdir(parents=True, exist_ok=True)
    parts = []
    with zipfile.ZipFile(package) as archive:
        for offset, name, data in load_parts(archive, tag):
            path = firmware / Path(name).name
            path.write_bytes(data)
            parts.append({
                "offset": offset, "path": path.relative_to(target).as_posix(),
                "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                "md5": hashlib.md5(data, usedforsecurity=False).hexdigest(),
            })
    has_ota = any(part["offset"] == OTA_LAYOUT[-1][0] for part in parts)
    manifest = {"version": tag, "chipFamily": "ESP32-S3",
                "layout": "ota-v1" if has_ota else "factory", "parts": parts}
    (firmware / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if has_ota:
        app = next(part for part in parts if part["offset"] == 0x10000)
        (firmware / "update.json").write_text(json.dumps({
            "board": "read-pico-esp32s3", "version": tag,
            "size": app["size"], "sha256": app["sha256"],
        }, indent=2) + "\n", encoding="utf-8")
    return manifest


def build(args):
    release_key(args.tag)
    if hashlib.sha256(args.esptool.read_bytes()).hexdigest() != TOOL_SHA256:
        raise ValueError("Unexpected esptool-js package digest")
    target = args.output
    target.mkdir(parents=True, exist_ok=True)
    shutil.copytree(ROOT / "web/install", target, dirs_exist_ok=True)
    index = target / "index.html"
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
    # 根目录只指向最新版。 / Only the latest release owns the root update feed.
    manifest = write_firmware(target, args.tag, args.firmware)
    tags = [args.tag]
    if args.include_history:
        for tag, package in released_archives(args.tag):
            write_firmware(target, tag, package)
            tags.append(tag)
    shutil.copyfile(target / "firmware" / args.tag / "manifest.json", target / "manifest.json")
    update = target / "update.json"
    if manifest["layout"] == "ota-v1":
        shutil.copyfile(target / "firmware" / args.tag / "update.json", update)
    else:
        update.unlink(missing_ok=True)
    options = "".join(
        f'<option value="{tag}">{tag} 正式版{"（最新）" if tag == args.tag else ""}</option>'
        for tag in tags
    )
    html = index.read_text(encoding="utf-8")
    index.write_text(html.replace("{{VERSION}}", args.tag)
                     .replace("{{FIRMWARE_OPTIONS}}", options), encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--firmware", type=Path, required=True, help="The released Glint-reader.zip")
    parser.add_argument("--esptool", type=Path, required=True, help="Official esptool-js 0.7.1 npm tarball")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--include-history", action="store_true", default=os.getenv("GITHUB_ACTIONS") == "true",
                        help="Include previous public releases using gh (default on GitHub Actions)")
    build(parser.parse_args())
