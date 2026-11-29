# Glint

Glint is community firmware for the MindReset Read Pico. Scan a code to open your WeRead bookshelf, download a book to the card, and read it offline. The home card shows the account’s reading time for today alongside the reader’s upload status. A little black cat greets you at startup and curls up when the reader sleeps.

[Install from your browser](https://xiixiixixi.github.io/glint-reader/) · [Offline downloads](https://github.com/xiixiixixi/glint-reader/releases/latest) · [Installation guide in Chinese](docs/INSTALL.md) · [日本語](README.ja-JP.md)

## Read your first book

1. Install the release for the Read Pico. On the home screen, open **传书配网** to connect the device to Wi-Fi.
2. Open **微信读书** and scan the code on the e-ink display with the WeRead mobile app. Choose a book from your shelf and download it to the microSD card.
3. Open the downloaded book to read offline. When the reader reconnects, it can send your reading position and time. For files you import yourself, open **本地图书**. Those files keep their progress on the reader.
4. With the card inserted, open **设置 → 字体 → 下载完整字库** to download the full Chinese font over Wi-Fi. [Font files and installation notes](sdcard/README.md)

The menus above are shown as they appear on the device. If the home card says **待开通统计**, the account needs access to WeRead’s daily statistics. [WeRead setup notes](components/weread/README.md)

Glint builds on MindReset’s firmware. Its WeRead client is independently implemented using protocol information from CrossMux. [Original firmware](https://github.com/MindReset/read_pico_firmware) · [WeRead credits](components/weread/README.md) · [Glint support](SUPPORT.md)
