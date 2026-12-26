# TF 卡部署 / TF card deployment

从微光 v0.4.1 起，可在[微光安装页](https://xiixiixixi.github.io/glint-reader/)用数据线[导入自定义字体](../docs/INSTALL.md#导入和切换字体)。在小纸「设置 → 字体 → 切换字体」中可以删除自定义字体。内置字体和完整字库不能删除。

Glint v0.4.1 and later support importing custom fonts over USB from the [web installer](https://xiixiixixi.github.io/glint-reader/). Open **设置 → 字体 → 切换字体** to select or remove a custom font. The built-in font and full Chinese font cannot be deleted.

## 完整中文字库 / Full Chinese font

小纸连上无线网后，进入「设置 → 字体 → 下载完整字库」。下载和校验完成后，完整寒蝉端黑体与许可证会保存在卡内。若要离线安装，将本目录的 `fonts/` 整个复制到存储卡根目录，包括字体及 `OFL.txt`。也可在设备传书网页上传 `ChillDuanSansVF.ttf`，保存后停止传书。安装后进入「设置 → 字体」，小纸会校验卡上的完整字库。未选择过字体时会自动启用完整字库。若之前手动选过字体，小纸会保留你的选择，可在「切换字体」中改用「完整字库」。网页只接受 TTF（字体文件），许可文本随本部署目录保留。

With the card inserted and Wi-Fi connected, open **设置 → 字体 → 下载完整字库** to install the complete font and its license. For offline installation, copy the entire `fonts/` directory, including `OFL.txt`, to the card root. You can also upload `ChillDuanSansVF.ttf` from the transfer webpage and stop transfer after saving. After offline installation, open **设置 → 字体** to verify the full font. It activates automatically unless you previously selected a font. In that case, choose **切换字体 → 完整字库** to switch to it. The webpage accepts TTF files. Keep the license with this deployment package.

此字体不嵌入固件，不占用内置图书分区；运行时按需从 TF 卡读取。没有 TF 卡时，仍使用仅覆盖界面与演示文字的内置子集。

This font is not embedded in firmware and does not consume the internal book partition. It is read from the TF card on demand. Without a card, the built-in subset covers the UI and demo text only.

## 字体来源与许可 / Font source and license

- 字体 / Font: ChillDuanSans VF，寒蝉端黑体。
- 上游发行 / Upstream release: [Warren2060/ChillDuanSans v1.30](https://github.com/Warren2060/ChillDuanSans/releases/tag/v1.30).
- 发行包 / Archive: `ChillDuanSans.v1.30.zip`，原文件 / original entry: `ChillDuanSans v1.3/ChillDuanSansVF.ttf`.
- 文件大小 / File size: 16,320,196 bytes.
- SHA-256: `966286fc44907d4123528e1efb98c08e51fff013cd083140fdad1bf6b593555c`.
- 随附字体逐字节保留上游原文件，未经子集化、重命名或修改；版权声明和 SIL Open Font License 1.1 原文见 [fonts/OFL.txt](fonts/OFL.txt)。
  The bundled font is byte-identical to the upstream original, without subsetting, renaming or modification. Copyright notices and the SIL Open Font License 1.1 are preserved in [fonts/OFL.txt](fonts/OFL.txt).

字体适用 OFL-1.1，不适用本仓库主体的 Apache-2.0。允许随软件部署、嵌入和再分发，但须保留版权和许可，不得单独销售字体；修改版须遵守保留字体名称等条款。以随附许可原文为准。

The font is licensed under OFL-1.1, not the repository's Apache-2.0 license. It may be bundled, embedded and redistributed with software while retaining copyright and license notices; it must not be sold on its own. Modified versions must follow the reserved font name conditions and other terms. The bundled license text governs.

内置 `main/assets/builtin.ttf` 是此字体的界面子集，生成器将其字体名设为 `Read Pico UI`，保留原版权与许可字段，以区别于未修改的上游字体。

The embedded `main/assets/builtin.ttf` is a UI subset. Its generator uses the font name `Read Pico UI` and preserves original copyright and license fields, distinguishing it from the unmodified upstream font.
