"""Package a production build for both the USB installer and on-device updates."""
import argparse
import hashlib
from pathlib import Path
from tempfile import TemporaryDirectory
import zipfile

from build_installer_site import OTA_LAYOUT, ROOT, load_parts


def package(build_dir, tag, output):
    output.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output) as temp:
        staging = Path(temp)
        firmware = staging / "Glint-reader.zip"
        with zipfile.ZipFile(firmware, "w", zipfile.ZIP_DEFLATED) as archive:
            for name in ["flash_args", *(name for _, _, name in OTA_LAYOUT)]:
                archive.write(build_dir / name, name)
        with zipfile.ZipFile(firmware) as archive:
            list(load_parts(archive, tag))

        fonts = staging / "Glint-fonts.zip"
        with zipfile.ZipFile(fonts, "w", zipfile.ZIP_DEFLATED) as archive:
            for name in ("fonts/ChillDuanSansVF.ttf", "fonts/OFL.txt"):
                archive.write(ROOT / "sdcard" / name, name)
        sums = staging / "SHA256SUMS.txt"
        sums.write_text("".join(
            f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n"
            for path in (firmware, fonts)
        ), encoding="ascii")
        for path in (firmware, fonts, sums):
            path.replace(output / path.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--tag", required=True, help="The exact vX.Y.Z embedded in the production build")
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    package(options.build, options.tag, options.output)
