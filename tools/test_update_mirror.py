"""Check CDN publication, immutable version paths and old-device compatibility."""
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import TestCase, main
from unittest.mock import patch

from publish_update_mirror import publish
from verify_update_sources import OK, check, refresh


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
    @patch("verify_update_sources.fetch")
    def test_cache_receipt_and_downloads(self, fetch):
        path = "/gh/owner/repo@updates/stable/update.json"
        status = {"throttled": False, "providers": {"CF": True, "FY": True}}
        fetch.return_value = json.dumps({"status": "finished", "paths": {path: status}})
        self.assertEqual(refresh(path), "已受理")
        fetch.return_value = json.dumps({"status": "finished", "paths": {path: {"throttled": True}}})
        with patch("builtins.print"):
            self.assertEqual(refresh(path), "被限流")
        with TemporaryDirectory() as temp:
            app = make_site(Path(temp), "v0.4.0")
            manifest = (Path(temp) / "update.json").read_bytes()
            expected = json.loads(manifest)
            fetch.return_value = json.dumps(dict(expected, version="v0.3.2"))
            self.assertEqual(check(path, expected, False), "返回 v0.3.2")
            pinned = "/firmware/v0.4.0/update.json"
            fetch.side_effect = [manifest, bytes(expected["size"]), manifest, app.read_bytes()]
            self.assertNotEqual(check(pinned, expected, True), OK)
            self.assertEqual(check(pinned, expected, True), OK)

    def test_publish_retry_and_preserve(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            site, mirror = root / "site", root / "updates"
            first = make_site(site, "v0.3.0")
            publish(site, mirror)
            first_manifest = (site / "update.json").read_bytes()
            self.assertFalse((mirror / "stable/update.json").exists())
            second = make_site(site, "v0.3.1")
            publish(site, mirror)
            publish(site, mirror)
            self.assertEqual((mirror / "stable/update.json").read_bytes(), (site / "update.json").read_bytes())
            self.assertEqual((mirror / first.relative_to(site)).read_bytes(), first.read_bytes())
            self.assertEqual((mirror / second.relative_to(site)).read_bytes(), second.read_bytes())
            expected = (site / "update.json").read_bytes()
            self.assertEqual((mirror / "firmware/v0.3.0/update.json").read_bytes(), first_manifest)
            pinned = mirror / "firmware/v0.3.1/update.json"
            self.assertEqual(pinned.read_bytes(), expected)
            pinned.write_bytes(first_manifest)
            with self.assertRaisesRegex(ValueError, "immutable"):
                publish(site, mirror)
            self.assertEqual(pinned.read_bytes(), first_manifest)
            pinned.write_bytes(expected)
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
