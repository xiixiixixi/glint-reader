# 在小纸 Pico 上安装 Glint（微光）

准备一台小纸 Pico、一根能传数据的 USB（通用串行总线）线和一张小纸能读取的存储卡。下面的地址对应 16 MB 闪存的小纸 Pico。若现用第三方系统把书放在机身内置空间，先导出想保留的文件。刷写会替换系统和分区表，存储卡可以先取出。

## 下载两个文件

- [固件包](https://github.com/xiixiixixi/glint-reader/releases/latest/download/Glint-reader.zip)含引导程序、分区表、应用及刷写地址清单。解压到电脑。
- [中文字体包](https://github.com/xiixiixixi/glint-reader/releases/latest/download/Glint-fonts.zip)含完整寒蝉端黑体和许可证。将解压得到的整个 `fonts` 文件夹放到存储卡根目录。卡上已有该字体时可以沿用。固件自带的精简字库用于界面，阅读中文正文建议使用完整字体。

## 在浏览器刷入

1. 用数据线连接小纸，打开设备。用电脑上的 Chrome（谷歌浏览器）或 Edge（微软浏览器）打开乐鑫网页工具，进入 **Program（烧写）** 区域，点 **Connect（连接）** 并选择设备串口。[乐鑫官方网页刷写工具](https://espressif.github.io/esptool-js/)
2. 用 **Add File（添加文件）** 凑齐三行，根据下表逐一选择解压后的文件和地址。**Erase all（擦除整片闪存）保持关闭**。若界面要求选择参数，使用 DIO（双线模式）、80 MHz、16 MB，与包内的 `flash_args` 相同。

   | 写入地址 | 文件 |
   | --- | --- |
   | `0x0000` | `bootloader/bootloader.bin` |
   | `0x8000` | `partition_table/partition-table.bin` |
   | `0x10000` | `Read_Pico.bin` |

3. 再次核对三行，点 **Program（烧写）**。等工具报告全部完成后断开连接。设备重新启动会出现缺耳黑猫，随后进入有「微信读书」卡片的首页。若仍停在下载模式，断开串口后重新开机。
4. 插回存储卡。在「设置 → 字体」点选一个样式来启用卡上的完整字体。进入「传书配网」连接家里的网络，再从首页打开「微信读书」，用手机上的微信读书应用扫码。

### 已安装命令行工具

在解压后的固件目录运行下列命令，适用于 esptool 5.x（乐鑫烧写工具）。把 `PORT` 换成电脑上实际显示的小纸串口，例如 Windows 的 `COM3` 或 Linux 的 `/dev/ttyACM0`。

```sh
python -m esptool --chip esp32s3 -p PORT -b 460800 --before usb-reset --after hard-reset write-flash "@flash_args"
```

## 装好后的三个常见问题

**一直找不到设备。** 换一根确定能传数据的线，让小纸开机，关闭占用串口的其他工具。浏览器需要支持网页串口功能，或使用上面的命令行方式。

**能看菜单，正文却有方框。** 检查卡上是否有 `fonts/ChillDuanSansVF.ttf`，再去「设置 → 字体」点一次样式。也可以通过「传书配网」提供的网页上传完整字体。[字库部署说明](../sdcard/README.md)

**想回到原厂固件。** 按官方演示系统页面提供的说明操作。若需要迁移书籍，先通过存储卡保存。[原厂演示系统](https://dot.mindreset.tech/docs/read_0/demo_firmware)
