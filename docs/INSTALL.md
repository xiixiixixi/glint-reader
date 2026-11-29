# 在小纸 Pico 上安装微光

准备一台小纸 Pico、一台电脑和一根能传数据的线。书和完整字库保存在存储卡上，卡可以一直插在小纸里。如果当前用的是其他固件，而且书只存在机身内置空间，请先把想保留的书导出。

## 用网页安装

1. 在电脑上用 Chrome（谷歌浏览器）或 Edge（微软浏览器）打开[微光网页安装器](https://xiixiixixi.github.io/glint-reader/)。
2. 用数据线连上小纸并开机。点击网页上的安装按钮，在浏览器弹出的列表里选择小纸，再按提示开始写入。所需文件和写入位置由网页自动选好。
3. 等网页提示完成再拔线。小纸重启后，会先出现缺耳黑猫，再进入有「微信读书」卡片的首页。

## 在小纸上下载完整中文字库

1. 插好存储卡。从首页进入「传书配网」，连上能访问互联网的无线网络，然后返回。
2. 打开「设置 → 字体」，点「下载完整字库」。小纸会显示进度。下载约 16 MB，请留在字体页面，等小纸校验完成。
3. 看到字库已启用就可以打开书。字库只需安装一次，之后断网也能读。卡上已有完整字库可以沿用，原先自己选用的字体也会保留。

字库可以独立下载。只有打开自己的微信书架时，才需要用手机上的微信读书应用扫码登录。

## 遇到问题

**列表里没有小纸。** 确认小纸已开机，换一根能传文件的数据线。关闭占用设备的串口工具或其他刷机标签页，再回到安装页重试。

**手机上找不到连接按钮。** 请把安装页链接发到电脑，在桌面版 Chrome 或 Edge 打开。网页需要浏览器提供串口连接功能。

**字体下载中断，或正文出现方框。** 检查存储卡是否插好、有足够空间，无线网络是否能访问下载站，然后回「设置 → 字体」重试。网络不便时也可以在电脑上下载[离线字体包](https://github.com/xiixiixixi/glint-reader/releases/latest/download/Glint-fonts.zip)，解压后将整个 `fonts` 文件夹复制到存储卡根目录，再去「设置 → 字体」启用。[字库与许可证](../sdcard/README.md)

**想回到原厂固件。** 可以按原厂提供的步骤重装。如果准备迁移书籍，请先保存需要的文件。[原厂演示系统](https://dot.mindreset.tech/docs/read_0/demo_firmware)

<details>
<summary>手动安装与写入地址（已有烧写工具时使用）</summary>

从[版本发布页](https://github.com/xiixiixixi/glint-reader/releases/latest)下载并解压 `Glint-reader.zip`。对于 16 MB 闪存的小纸 Pico，包内的 `flash_args` 对应以下三个位置。

| 写入地址 | 文件 |
| --- | --- |
| `0x0000` | `bootloader/bootloader.bin` |
| `0x8000` | `partition_table/partition-table.bin` |
| `0x10000` | `Read_Pico.bin` |

用 esptool 5.x（乐鑫烧写工具）时，在解压目录里执行下面的命令，把 `PORT` 换成实际串口名。若使用图形工具，选 DIO（双线模式）、80 MHz、16 MB，并关闭全片擦除。

```sh
python -m esptool --chip esp32s3 -p PORT -b 460800 --before usb-reset --after hard-reset write-flash "@flash_args"
```

</details>
