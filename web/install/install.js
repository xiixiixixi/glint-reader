const button = document.querySelector("#install");
const status = document.querySelector("#status");
const progress = document.querySelector("#progress");

function show(message, error = false) {
  status.textContent = message;
  status.toggleAttribute("data-error", error);
}

function confirmLeaving(event) {
  event.preventDefault();
  event.returnValue = "";
}

// 小纸的原生 USB 串口需要完整的复位脉冲。/ Pulse reset on the onboard USB Serial/JTAG bridge.
function restartReader(loader) {
  return loader.after("custom_reset", false, "D0|R1|W200|R0|W200");
}

async function fetchFile(path) {
  const response = await fetch(path);
  if (!response.ok) throw new Error(`HTTP ${response.status}`);
  return response;
}

async function readFirmware() {
  const version = button.dataset.version;
  const manifest = await (await fetchFile(`./firmware/${version}/manifest.json`)).json();
  if (manifest.version !== version || manifest.chipFamily !== "ESP32-S3") throw new Error("Version mismatch");
  const spans = [[0, 0x8000, "bootloader.bin"], [0x8000, 0x9000, "partition-table.bin"],
                 [0x10000, 0x410000, "Read_Pico.bin"]];
  // 网页重装从首个系统分区启动，清除可能选中另一个系统的两份记录。
  // A web reinstall boots the first slot. Reset both copies of the previous slot selection.
  if (manifest.layout === "ota-v1") spans.push([0xd10000, 0xd12000, "ota_data_initial.bin"]);
  else if (!["v0.1.0", "v0.2.0", "v0.2.1"].includes(version) ||
           (manifest.layout !== undefined && manifest.layout !== "factory")) throw new Error("Unknown layout");
  if (manifest.parts?.length !== spans.length) throw new Error("Incomplete flash layout");
  return Promise.all(manifest.parts.map(async (part, index) => {
    const [start, end, basename] = spans[index];
    if (part.offset !== start || !Number.isSafeInteger(part.size) || part.size <= 0 ||
        part.size % 4 !== 0 || start + part.size > end || !/^[a-f0-9]{32}$/.test(part.md5) ||
        part.path !== `firmware/${version}/${basename}`) {
      throw new Error("Unexpected flash layout");
    }
    const data = new Uint8Array(await (await fetchFile(part.path)).arrayBuffer());
    const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", data));
    const hex = Array.from(digest, (b) => b.toString(16).padStart(2, "0")).join("");
    if (hex !== part.sha256 || data.length !== part.size) throw new Error("Invalid firmware");
    if (basename === "ota_data_initial.bin" &&
        (data.length !== end - start || !data.every((byte) => byte === 0xff))) {
      throw new Error("Invalid boot selection");
    }
    return { ...part, data, address: part.offset };
  }));
}

async function install() {
  const imports = document.querySelectorAll("#import, #showWall, #learnKeys, #personalize");
  const available = Array.from(imports).filter(control => !control.disabled);
  button.disabled = true;
  for (const control of available) control.disabled = true;
  progress.hidden = true;
  let transport;
  let loader;
  let canRestart = false;
  let guidance = "请关闭占用小纸的其他程序，检查数据线后重试。";
  window.addEventListener("beforeunload", confirmLeaving);
  try {
    show("请选中小纸的 USB JTAG/serial（调试串口），然后点「连接」。");
    const port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a, usbProductId: 0x1001 }] });
    show("正在下载并核对固件…");
    guidance = "固件文件未能完整下载。请检查网络，刷新本页再试。";
    const [{ Transport, ESPLoader }, parts] = await Promise.all([import("./vendor/esptool.js"), readFirmware()]);

    show("正在识别小纸，设备可能会重启一次…");
    guidance = "连接小纸失败。请关闭占用设备的其他窗口，重新连接数据线，再试一次。";
    transport = new Transport(port);
    loader = new ESPLoader({ transport, baudrate: 460800, romBaudrate: 460800 });
    await loader.main("usb_reset");
    canRestart = true;
    guidance = "设备型号不匹配。请选择 16 MB（兆字节）的小纸 Pico。";
    if (loader.chip.CHIP_NAME !== "ESP32-S3" || await loader.detectFlashSize() !== "16MB") {
      throw new Error("Unexpected target");
    }

    const totalSize = parts.reduce((sum, part) => sum + part.size, 0);
    let previousPercent = -1;
    progress.value = 0;
    progress.hidden = false;
    guidance = "写入中断。请保持小纸连接，重新点击安装。";
    canRestart = false;
    await loader.writeFlash({
      fileArray: parts, flashMode: "keep", flashFreq: "keep", flashSize: "keep", eraseAll: false, compress: true,
      reportProgress(index, written, total) {
        const completed = parts.slice(0, index).reduce((sum, part) => sum + part.size, 0);
        const percent = Math.floor(100 * (completed + parts[index].size * written / total) / totalSize);
        if (percent !== previousPercent) {
          previousPercent = percent;
          progress.value = percent;
          show(`正在写入 ${percent}% ，请保持连接。`);
        }
      },
    });
    show("正在核对小纸上写入的固件…");
    guidance = "设备上的固件校验失败。请保持小纸连接，重新点击安装。";
    for (const part of parts) {
      const actual = await loader.flashMd5sum(part.offset, part.size);
      if (actual.toLowerCase() !== part.md5) throw new Error("Flash verification failed");
    }
    progress.value = 100;
    try {
      await restartReader(loader);
      show("安装完成。小纸正在重启，看到黑猫和首页后就可以拔线。");
    } catch {
      show("固件已写入并校验通过。请断开数据线，重新开启小纸。");
    }
  } catch (error) {
    if (canRestart) {
      try { await restartReader(loader); } catch { /* 连接已经断开。/ The port may be gone. */ }
    }
    if (error.name === "NotFoundError" && !transport) {
      show("尚未选择小纸。确认设备已开机、数据线可传数据，然后再次点连接。");
    } else {
      console.error(error);
      show(guidance, true);
    }
  } finally {
    if (transport) {
      try { await transport.disconnect(); } catch { /* 设备重启可能已关闭串口。/ Reset may close the port. */ }
    }
    window.removeEventListener("beforeunload", confirmLeaving);
    button.disabled = false;
    for (const control of available) control.disabled = false;
  }
}

if (window.isSecureContext && typeof navigator.serial?.requestPort === "function") {
  button.disabled = false;
  show("用数据线连接小纸。已装新版可直接导入游戏和壁纸。");
  button.addEventListener("click", install);
} else {
  button.hidden = true;
  show("请在电脑上用 Chrome（谷歌浏览器）或 Edge（微软浏览器）打开本页，再用数据线连接小纸。");
}
