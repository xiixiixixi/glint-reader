# Glint

Glint is community firmware for the MindReset Read Pico. Scan a code to open your WeRead bookshelf, download a book to the card, and read it offline. The home card shows the account’s reading time for today alongside the reader’s upload status. A little black cat peeks over the Glint logo at startup.

[Install from your browser](https://xiixiixixi.github.io/glint-reader/) · [Offline downloads](https://github.com/xiixiixixi/glint-reader/releases/latest) · [Installation guide in Chinese](docs/INSTALL.md) · [日本語](README.ja-JP.md)

## Read your first book

1. Install the release for the Read Pico. On the home screen, open **传书配网** to connect the device to Wi-Fi.
2. Open **微信读书** and scan the code on the e-ink display with the WeRead mobile app. Choose a book from your shelf and download it to the microSD card.
3. Open the downloaded book to read offline. When the reader reconnects, it can send your reading position and time. For files you import yourself, open **本地图书**. Those files keep their progress on the reader.
4. With the card inserted, open **设置 → 字体 → 下载完整字库** to download the full Chinese font over Wi-Fi. [Font files and installation notes](sdcard/README.md)

The menus above are shown as they appear on the device. If the home card says **待开通统计**, the account needs access to WeRead’s daily statistics. [WeRead setup notes](components/weread/README.md)

**Custom fonts (v0.4.1 or later)** · Insert a microSD card, return to the home screen and connect the reader to your computer with a USB data cable. In the web installer, select **导入字体** to preview one or more `.ttf` files. Click **配对小纸**, select your reader and confirm the transfer. On the reader, open **设置 → 字体 → 切换字体** to select a font or delete a custom one. The built-in font and full Chinese font cannot be deleted.

## Update your reader

If you have v0.3.0 or later, connect to Wi-Fi and open **设置 → 系统更新**. Tap **检查更新** to check, **下载更新** to download, then **重启使用新版** to restart once the download is verified. For v0.2.1 and earlier, use the [web installer](https://xiixiixixi.github.io/glint-reader/) once to enable future on-device updates.

## Games and sleep wallpapers

Use Glint v0.4.0 or later. Insert a microSD card and connect the reader to your computer with a USB data cable. Open the installer in desktop Chrome or Edge. The reader can stay offline and you only need to pair it to transfer files.

- **Games** · Choose **安装游戏**, pair the reader and click **选择本地游戏文件**. Select one or more uncompressed `.gb` or monochrome-compatible `.gbc` files, 32 KiB to 2 MiB each. A card holds up to 100 games. Support varies by title. Color-only games, audio and multiplayer are unsupported. Games are not bundled.
- **Controls and saves** · Open **游戏** on the home screen with the keys on the right. Press the middle ring key to pause and see the controls. Tap **继续** to resume or **退出** to exit. Use the game's own save feature before exiting. Pausing does not create a save. **管理** lets you rename or remove a game while keeping its saves.
- **Wallpapers** · Select **导入壁纸 → 选择图片**. Drag and zoom each photo in the 684 × 1216 grayscale preview, then pair the reader and write the pictures. In **设置 → 休眠壁纸**, choose from seven built-in wallpapers or your pictures. Pick **固定** for one image, **轮播** to cycle or **随机** to shuffle on each sleep. Tap the bottom right button to apply. You can remove a custom image with **删除 → 确认删除**.

## Credits

Glint builds on MindReset’s firmware. Its WeRead client is independently implemented using protocol information from CrossMux. [Original firmware](https://github.com/MindReset/read_pico_firmware) · [WeRead credits](components/weread/README.md) · [Glint support](SUPPORT.md)

The handheld emulator uses [Peanut-GB by Mahyar Koshkouei](https://github.com/deltabeard/Peanut-GB/tree/d0bcca771c83a2638c93a9ae61f3d51f226dc905), including code from [SameBoy by Lior Halphon](https://github.com/LIJI32/SameBoy). Both are [MIT licensed](main/gb/peanut_gb.h).
