// 用真实网页读取发布文件，再模拟从旧系统和备用系统分区重装。
// Load published files through the real installer and simulate reinstalls from both layouts.
import assert from "node:assert/strict";
import { webcrypto, createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { join } from "node:path";
import vm from "node:vm";

const site = process.argv[2];
if (!site) throw new Error("Usage: node tools/test_installer_flash.mjs <assembled-site>");
const manifest = JSON.parse(await readFile(join(site, "manifest.json")));
const ota = manifest.layout === "ota-v1";
const installer = await readFile(join(site, "install.js"), "utf8");
const manifestPath = `./firmware/${manifest.version}/manifest.json`;
const pathsRead = [];
let offered = manifest;
const controls = { dataset: {}, value: manifest.version, addEventListener() {}, toggleAttribute() {} };
const context = vm.createContext({
  document: { querySelector: () => controls }, window: {}, crypto: webcrypto,
  fetch: async path => {
    pathsRead.push(path);
    if (path === manifestPath) return Response.json(offered);
    return new Response(await readFile(join(site, path)));
  },
});
vm.runInContext(installer, context);
const parts = await context.readFirmware();
const app = parts.find(p => p.offset === 0x10000);
const expected = [0, 0x8000, 0x10000];
if (ota) expected.push(0xd10000);
assert.deepEqual(Array.from(parts, p => p.offset), expected);

// 旧微光与已经在线更新过的小纸都保留设置、机内书库、备用系统区。
// Both the legacy reader and a reader running its second slot retain settings, books and that slot.
for (const oldSelector of [0xff, 0x51]) {
  const memory = Buffer.alloc(0x1000000, 0xa7);
  memory.fill(oldSelector, 0xd10000, 0xd12000);
  for (const part of parts) memory.set(part.data, part.offset);
  assert(memory.subarray(0x9000, 0x10000).every(b => b === 0xa7));
  assert(memory.subarray(0x410000, 0xd10000).every(b => b === 0xa7));
  assert(memory.subarray(0xd10000, 0xd12000).every(b => b === (ota ? 0xff : oldSelector)));
  assert(memory.subarray(0x10000, 0x10000 + app.size).equals(app.data));
}

if (ota) {
  const update = JSON.parse(await readFile(join(site, "update.json")));
  assert.deepEqual(update, {
    board: "read-pico-esp32s3", version: manifest.version, size: app.size,
    sha256: createHash("sha256").update(app.data).digest("hex"),
  });
  offered = { ...manifest, parts: manifest.parts.slice(0, -1) };
  await assert.rejects(context.readFirmware(), /Incomplete flash layout/);
  delete offered.layout;
  await assert.rejects(context.readFirmware(), /Unknown layout/);
}
offered = { ...manifest, parts: manifest.parts.map((p, i) => i === 0 ? { ...p, offset: 0x9000 } : p) };
await assert.rejects(context.readFirmware(), /Unexpected flash layout/);
assert(pathsRead.includes(app.path));
console.log("Verified installer bytes, data preservation and boot selection for " + manifest.version);
