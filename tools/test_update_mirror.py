"""Check CDN publication, immutable version paths and old-device compatibility."""
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import TestCase, main

from publish_update_mirror import publish


def make_site(path, version):
    image = bytearray(256)
    image[48:48 + len(version)] = version.encode("ascii")
    image[80:89] = b"Read_Pico"
    app = path / "firmware" / version / "Read_Pico.bin"
    app.parent.mkdir(parents=True)
    app.write_bytes(image)
    (path / "update.json").write_text(json.dumps({
        "version": version, "board": "read-pico-esp32s3", "size": len(image),
        "sha256": hashlib.sha256(image).hexdigest(),
    }))
    return app


class UpdateMirrorTest(TestCase):
    def test_publish_retry_and_preserve(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            site, mirror = root / "site", root / "updates"
            first = make_site(site, "v0.3.0")
            publish(site, mirror)
            self.assertFalse((mirror / "stable/update.json").exists())
            second = make_site(site, "v0.3.1")
            publish(site, mirror)
            publish(site, mirror)
            self.assertEqual((mirror / "stable/update.json").read_bytes(), (site / "update.json").read_bytes())
            self.assertEqual((mirror / first.relative_to(site)).read_bytes(), first.read_bytes())
            self.assertEqual((mirror / second.relative_to(site)).read_bytes(), second.read_bytes())
            expected = (site / "update.json").read_bytes()
            verified = second.read_bytes()
            modified = verified[:-1] + bytes([verified[-1] ^ 1])
            second.write_bytes(modified)
            replacement = json.loads(expected)
            replacement["sha256"] = hashlib.sha256(modified).hexdigest()
            (site / "update.json").write_text(json.dumps(replacement))
            with self.assertRaisesRegex(ValueError, "different manifest"):
                publish(site, mirror)
            self.assertEqual((mirror / "stable/update.json").read_bytes(), expected)
            (site / "update.json").write_bytes(expected)
            second.write_bytes(verified)
            target = mirror / second.relative_to(site)
            target.write_bytes(modified)
            with self.assertRaisesRegex(ValueError, "immutable"):
                publish(site, mirror)
            target.write_bytes(verified)
            second.write_bytes(b"broken")
            with self.assertRaisesRegex(ValueError, "does not match"):
                publish(site, mirror)
            old = root / "old"
            make_site(old, "v0.3.0")
            with self.assertRaisesRegex(ValueError, "newer"):
                publish(old, mirror)


if __name__ == "__main__":
    main()
