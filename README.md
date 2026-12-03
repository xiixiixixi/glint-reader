# Glint（微光）· 小纸 Pico 阅读固件

![Glint 的缺耳黑猫，以及首页和休眠画面](docs/images/glint-cover.png)

出门前，在小纸上把微信书架里的书下载好。路上断网也能翻页，短按电源键就合上书，再按一下回到刚才那页。重新联网后，小纸会把阅读位置和时长传回微信读书。

**[用网页安装到小纸](https://xiixiixixi.github.io/glint-reader/) · [第一次安装指南](docs/INSTALL.md) · [离线安装包和版本记录](https://github.com/xiixiixixi/glint-reader/releases)**

在电脑上用 Chrome（谷歌浏览器）或 Edge（微软浏览器）打开安装页，用数据线连上小纸，点按钮选择设备即可刷入。首次使用时，在小纸上打开「传书配网」连上无线网，再到「设置 → 字体 → 下载完整字库」。存储卡可以一直留在机内。

适用设备为 **小纸 Pico（Read Pico）**，4.7 英寸墨水屏，ESP32-S3 主控，16 MB 闪存。Glint 是基于原厂固件开发的独立社区项目。[English guide（英文）](README.en.md) · [日本語（日文）](README.ja-JP.md)

## 从书架到正文

| 想做什么 | 在小纸上怎么做 |
| --- | --- |
| 读微信书架上的书 | 在「传书配网」连接无线网络，进入「微信读书」，用手机上的微信读书应用扫描屏幕二维码。轻点书名下载，下载完成后点「打开阅读」。以后再点这本书就能直接打开。 |
| 读自己的电子书 | 把 TXT（纯文本）或 EPUB（电子书）放进存储卡的 `books/` 目录，也可以打开「传书配网」，在同一网络下用浏览器上传。从「本地图书」打开，设备会记住阅读位置。 |
| 接着手机上的位置读 | 打开同一本微信读书下载的书。页脚出现「云端」提示时，点开可以「继续云端位置」或「保留本页」。阅读菜单的「立即同步」可随时重查。 |
| 更新小纸系统 | 首页有新版本时会提示。打开「设置 → 系统更新」可以检查版本、看下载进度，安装完成后自行选择何时重启。使用 v0.2.1 或更早系统的设备，先用网页安装一次新版。 |
| 把这一页看舒服 | 在「设置 → 字体」选「清爽」「标准」或「醒目」三种字重。每本书可以单独调字号。左右按键翻页，点开 EPUB 插图还能返回原处。 |
| 看剩余电量 | 首页和阅读页显示电池百分比。小纸按电压估算电量，充电时数字可能停在插线前的数值，充满后会显示 100%。 |
| 暂停一下 | 短按电源键休眠，也可以放下小纸，静置 5 分钟后自动休眠。再短按一次回到原页。需要关机时进入「设置 → 休眠与关机」。 |

<p align="center">
  <a href="docs/images/home.png"><img src="docs/images/home.png" width="255" alt="小纸首页，微信读书卡片显示今日阅读与本机同步状态"></a>
  &nbsp;
  <a href="docs/images/shelf.png"><img src="docs/images/shelf.png" width="255" alt="微信读书演示书架，书名右侧显示已下载或阅读进度"></a>
</p>

左图是未登录的首页，右图是使用虚构书目的微信书架。两张预览都由固件的界面代码绘制，点击可看原尺寸。

## 我刚读的几分钟，传上去了吗？

首页把两种读数放在同一张微信读书卡片里。

| 屏幕上的字 | 它在回答什么 |
| --- | --- |
| **云端今日阅读** | 微信读书账号今天一共读了多久。按北京时间统计，包含同一账号在其他设备上产生的记录。 |
| **本机阅读同步** | 「已上传」是这台小纸累计收到成功回执的时长。「待上传」是还有待发送或正在上传的时长。 |

联网阅读时，每累计 30 秒待传时长，小纸就尝试上传。提前退出书页也会提交剩余的秒数。休眠前会先存卡，有可用连接时也尝试传完尾数。休眠期间关闭无线网络，醒来后继续处理待传记录。

断网时，阅读位置和时长分别保存在存储卡上。重新联网后，小纸先核对云端位置，你可以保留本页，也可以从手机读到的地方继续。已经发出却没收到答复的时长只记在诊断日志里，避免重复上报。

书从哪里来，决定它怎样计时。用 Glint 从微信书架下载的书，即使从「本地图书」打开，也会按下载索引同步。自己导入的同名电子书只保存本地进度。若首页提示「待开通统计」，请用同一账号在微信读书官方页面完成「快速配置」。[微信读书统计授权](https://weread.qq.com/r/weread-skills)

## 同一台小纸，还能怎么读？

官方共创目录里有多种阅读系统。下面按各项目公开介绍的侧重点列出，方便挑选。[小纸社区固件目录](https://dot.mindreset.tech/docs/service/co_create/software/read)

| 项目 | 适合优先看重的体验 |
| --- | --- |
| **Glint（微光）** | 常用微信书架，也读自己的电子书，希望从扫码下载、离线阅读到查看上传回执都在小纸上完成。 |
| [CrossMux](https://github.com/0x1abin/crossmux) | 多设备中文阅读、阅读统计和可扩展的轻应用。 |
| [RickyOS](https://github.com/chinoryunqin/RickyOS) | 希望在阅读器上也使用日常生活工具。 |
| [Pico Page](https://github.com/eMUQI/pico-page) | 常读本地 EPUB、使用离线词典，或通过 KOReader（跨设备阅读软件）接续阅读位置。 |

## 实测与源码

首个公开版的发布包使用已刷入小纸的应用镜像。实机启动后进入首页、挂载存储卡，并成功取回已登录账号的今日时长。电脑上也单独验过阅读计时。读 12 秒、离开正文 6 秒、回来再读 2 秒，结果计入 14 秒。账号的云端读数和手机页面何时刷新是两个环节。

使用 ESP-IDF v6.1（乐鑫开发框架），在已激活的开发环境中运行以下命令。安装包用户可以跳过这一步。

```sh
git clone https://github.com/xiixiixixi/glint-reader.git
cd glint-reader
idf.py set-target esp32s3
idf.py build
```

微信读书核心测试可在电脑上运行 `make -C components/weread/host test`。[阅读与同步实现](components/weread/README.md) · [存储卡与字库](sdcard/README.md) · [反馈问题](https://github.com/xiixiixixi/glint-reader/issues)

## 出处与许可

Glint 基于 MindReset（思维重置）的小纸原厂固件 `6a247cc`。微信读书客户端参考 CrossMux 的公开协议实现。感谢原作者开放这些工作。[原厂源码基线](https://github.com/MindReset/read_pico_firmware/tree/6a247cc94420b85c650b32a6b2c063a360070eee) · [固件许可证 Apache-2.0](LICENSE) · [CrossMux 许可](components/weread/LICENSE_CROSSMUX)

墨水屏驱动、板级波形、字体、拼音检索和图像解码组件保留各自许可。完整寒蝉端黑体随字体包附带授权文件。[墨水屏驱动](components/epdiy/LICENSE) · [面板波形](components/e0470_epaper_waveform/LICENSE) · [寒蝉端黑体](sdcard/fonts/OFL.txt) · [拼音数据](components/read_pico_search/README.md) · [图像解码](main/book/vendor/README.md) · [板级蜂鸣驱动](components/pwm_audio/LICENSE)
