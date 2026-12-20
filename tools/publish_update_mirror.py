"""Add one verified release to a checkout of the public device-update branch."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil


def version_number(text):
    match = re.fullmatch(r"v(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)", text)
    if not match:
        raise ValueError("Expected a stable release version")
    return tuple(map(int, match.groups()))


def publish(site, mirror):
    manifest = (site / "update.json").read_bytes()
    release = json.loads(manifest)
    version = release["version"]
    new_version = version_number(version)
    if release["board"] != "read-pico-esp32s3":
        raise ValueError("Unexpected reader model")
    path = Path("firmware") / version / "Read_Pico.bin"
    image = (site / path).read_bytes()
    digest = hashlib.sha256(image).hexdigest()
    if (release["size"] != len(image) or not 0 < len(image) <= 4 * 1024 * 1024
            or release["sha256"] != digest
            or image[48:80].split(b"\0", 1)[0] != version.encode("ascii")
            or image[80:112].split(b"\0", 1)[0] != b"Read_Pico"):
        raise ValueError("Image does not match the official release manifest")
    output = mirror / path
    stable = mirror / "update.json"
    if stable.exists():
        previous = json.loads(stable.read_bytes())
        previous_version = version_number(previous["version"])
        if previous_version > new_version:
            raise ValueError("Refusing to replace a newer published release")
        if previous_version == new_version and previous != release:
            raise ValueError("This published version already has a different manifest")
    if output.exists() and hashlib.sha256(output.read_bytes()).hexdigest() != digest:
        raise ValueError("A published image is immutable")
    pinned = output.with_name("update.json")
    if pinned.exists() and json.loads(pinned.read_bytes()) != release:
        raise ValueError("A published version manifest is immutable")
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.exists():
        shutil.copyfile(site / path, output)
    if not pinned.exists():
        pinned.write_bytes(manifest)
    stable.write_bytes(manifest)
    # 旧版仍使用根路径，备用渠道从 0.3.1 起使用独立固定入口。
    # Keep the original root endpoint. The CDN fallback starts at a fresh stable path in 0.3.1.
    if new_version >= (0, 3, 1):
        alias = mirror / "stable" / "update.json"
        alias.parent.mkdir(exist_ok=True)
        alias.write_bytes(manifest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("site", type=Path)
    parser.add_argument("mirror", type=Path)
    options = parser.parse_args()
    publish(options.site, options.mirror)
