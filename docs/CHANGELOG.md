# 版本变更 / Changelog

按日期和作者简述对用户可见的功能变化；详细实现历史见 Git。使用方法见 [README](../README.zh-CN.md)。
User-visible changes by date and author; Git retains implementation history. See [README](../README.md) for usage.

## v0.4.1 · 自定义字体

- 安装页新增「导入字体」。用数据线批量导入 `.ttf` 文件，可先在电脑上预览。同名文件会跳过。
- 在「设置 → 字体 → 切换字体」点名称即可换字。删除正在用的自定义字体时，小纸会先切回内置字体。内置字体和完整字库不能删除。
- 安装页在游戏、壁纸和字体按钮下方标明最低固件版本。右上角可前往微光仓库加星。

## v0.4.0 · 掌机游戏与休眠壁纸

- 首页新增「游戏」。用数据线从网页批量导入本地 `.gb` 和兼容黑白掌机的 `.gbc` 文件，每张存储卡最多 100 款。可在小纸上改名、删除，保留已有存档。
- 横屏游戏中按圈键暂停并查看按键图，可点「继续」或「退出」。退出前请在游戏里存档。
- 「设置 → 休眠壁纸」提供七张内置小猫壁纸和自定义照片。可固定一张，也可每次休眠时轮播或随机换图。支持在小纸上删除自定义壁纸。
- 安装页支持多选照片、逐张拖动和缩放取景。手机也可通过「传书配网」上传壁纸。
- 开机时小猫从微光字标上探头。首页左侧显示小猫，右侧显示电量。

## v0.3.2 · 阅读时长每 30 秒尝试同步

- 阅读微信读书下载的书时，每累计 30 秒待传时长，小纸会在后台尝试同步。提前退出书页时也会上传剩余的秒数。断网时记录继续保存在存储卡上。
- 短按电源键或自动休眠前先存卡。已有无线连接时尝试同步尾数，来不及发送的留到唤醒后处理。
- 首页显示云端今日阅读、本机已上传和待上传的时长。缺少明确回执的历史时长保留在诊断日志中。

## v0.3.1 · 更新下载备用地址

- 小纸无法连接某个更新站点时，会自动尝试同一固件的备用地址，并核对下载内容。当前阅读位置、账号和书库都保留。

## v0.3.0 · 跨设备续读与系统更新

- 微信读书正文可查询云端位置，在「继续云端位置」和「保留本页」之间选择，也可以手动重新同步。手机和小纸字号不同，仍会按章节文字定位。
- 离线阅读分别保存位置和时长。恢复网络后，设备核对云端位置并分批补传时长，首页显示待传与回执。遇到未收回执的请求，单列未确认秒数。
- 首页提醒新版本，在「设置 → 系统更新」可查看、下载并重启。首次从旧版升级用数据线；完成这一次升级后，后续版本可直接在小纸上安装。

## v0.2.1 · 电量显示与自动休眠

- 首页和阅读页显示剩余电量，可以看到小纸是否正在充电。
- 首页、正文和空闲的微信书架静置 5 分钟会自动休眠。下载中的书和字库可以继续传完，短按电源键可回到原页。

## v0.2.0 · 网页安装与字库下载

- 电脑浏览器可以直接连接小纸并安装固件，安装页自动选择所需文件与写入位置。
- 在「设置 → 字体」点击「下载完整字库」，小纸会把寒蝉端黑体下载到存储卡并校验。

## v0.1.0 · 微光首次公开版

- 首页集中微信书架、云端今日阅读和本机上传回执。导入自己的电子书也能离线读，阅读位置各自保存。
- 设置提供三种字重，短按电源即可休眠或回到原页。
- 缺耳黑猫出现在开机、读书加载、设置和休眠画面。此版本聚焦文字与插图阅读。

## 2026-11-28

- Glint 固件在开机、关机和加载时显示同一只小黑猫。
  Glint shows its black kitten at startup, shutdown, and while loading.
- 短按电源键休眠，再短按回到原页。进出休眠各刷新一次屏幕。无操作 24 小时后进入休眠，在设置中可手动关机。关机后按住电源键约一秒开机。
  A short press puts the device in standby. Short-press again to return to the same page. Entering or leaving standby refreshes the screen once. Inactivity triggers standby after 24 hours. Shut down from Settings and hold the power key for about one second to start again.
- 书架标明微信读书、本地和内置图书。微信读书下载的书从任一书架打开都可以同步进度和时长。设置里的存储卡页面可格式化存储卡，清空前需再次确认。
  The bookshelf identifies WeRead downloads, local imports, and internal books. WeRead downloads sync progress and time from either shelf. Settings offers card formatting with an explicit confirmation.
- 首页：微信读书卡片新增账户「云端今日阅读」，从微信读书的阅读统计读取，与本机上传时长分别显示。
  Home: show the account's reading total for today from WeRead's statistics alongside device upload totals.
- 返回与字体：底栏右箭头直达首页，返回逐级回退。正文粗细可选清爽、标准、醒目三档。
  Navigation and fonts: the footer arrow goes straight Home, Back returns to the previous page, and the reader offers three text weights.
- 首页将微信读书入口和上传状态放在同一张卡片上。
  The home card groups the WeRead shortcut and upload status.
- 微信读书：上传时长以服务器回执为准，分开显示已上传、待上传和未确认。已上传时长从本版开始在存储卡上累计，旧的待上传队列仍可读取。
  WeRead: show acknowledged, pending, and unconfirmed time separately. Confirmed totals accumulate on the card from this build, and old queues remain readable.
- 微信读书在上传后核对云端阅读位置，失败的进度保留待重试。
  WeRead checks the cloud reading position after upload and keeps pending progress for a retry.

## 2026-11-26

- 微信读书：新增「微信读书 WeRead」页。扫码登录后显示书架，整本下载到 TF 卡，交给原厂阅读器阅读；出版书与网文都支持。
  WeRead: add the "微信读书 WeRead" page. Scan to log in, browse the shelf, download a whole book to the TF card and read it with the stock reader; published books and web novels both work.
- 进度与时长：阅读微信读书下载的书时自动上传进度和阅读时长（打开、翻页、离开阅读器时），离线先记账，联网后补传。
  Progress and time: reading a WeRead download uploads progress and reading time automatically (open, page turns, leaving the reader); offline time is recorded and sent later.
- 传书：新增读取已保存 Wi-Fi 凭据的接口，供微信读书页联网；密码仍不进入状态与日志。
  Transfer: add an interface that reads the saved Wi-Fi credentials for the WeRead page; passwords still stay out of status and logs.

## 2026-10-09

- 锁屏：未单独选择时默认关机（EN=0，长按约 1 秒开机）。已保存的浅睡或深睡不变。
  Power-key lock defaults to power-off when no mode is stored. A saved light or deep choice stays.
- 空闲 2 分钟自动锁屏，睡眠档仍按已选的浅睡、深睡或关机。传书页停留期间不计时。
  Lock after 2 minutes idle, using the saved light, deep, or power-off mode. The transfer page does not count idle time.

## 2026-09-28 · UNSaWEN

- 阅读：进入书架先确认是否续读；ZIP目录连续读取、字宽测量不生成位图，当前章先排起始/续读页，其余分页分批补齐。
  Confirm resume before opening the last book; read ZIP directories sequentially, measure advances without rasterizing, and paginate the initial/resume pages before completing the chapter incrementally.
- EPUB插图：默认占位，点击后单独预览本地JPEG/PNG，返回保持正文位置；标题前的章首图片及同资源单独标为标题图，其他重复图片提示本次已读章节中最早出现的位置，开章不再反复解码重复图片。
  Show image placeholders and load local JPEG/PNG previews only on tap, returning to the same text position; label opening title images and matching resources separately, retaining earliest-visited hints for other repeated illustrations and avoid decoding images on chapter opening.
- 手势：滑动翻页阈值由120缩短到64像素，保留抬手提交、轻点容差和短拖取消。
  Reduce swipe distance from 120 to 64 pixels while retaining release-to-commit, tap tolerance and short-drag cancellation.
- EPUB：ZIP 条目、资源项及章节上限提高到 32768，使用固定窗口扫描ZIP目录和紧凑索引查找，标题按实际长度保存，OPF/导航上限4 MiB；打开和排版显示等待提示，失败显示具体原因。
  Raise EPUB ZIP, manifest and spine limits to 32768, scan ZIP directories through a fixed window, use compact indexed lookup and actual-length titles, and allow 4 MiB OPF/navigation metadata; show parsing/layout wait hints and failure reasons.
- WiFi：TF 卡支持上传完整 TTF 字体，32 MiB 上限、同名确认、提交前结构校验及中断恢复；传书期间暂停卡上字体读取，离页恢复。
  Upload complete TTF fonts to TF over WiFi with a 32 MiB limit, confirmed replacement, pre-commit structural checks and interruption recovery; suspend card font reads during transfer and resume on exit.
- 部署：随仓库提供未修改的 ChillDuanSans VF v1.30、原 OFL-1.1 许可和来源校验；内置子集命名为 Read Pico UI，保留原版权与许可。
  Bundle unmodified ChillDuanSans VF v1.30, original OFL-1.1 terms and source verification; name the embedded subset Read Pico UI and retain attribution and licensing.

## 2026-09-27 · UNSaWEN

- EPUB 图片位置增加“[图片]”占位，避免纯图片章节显示为空白；暂不解码图片。
  Show “[图片]” placeholders at EPUB image positions so image-only chapters are visible; image decoding is not yet supported.

- 修复长篇 EPUB 因条目或章节超过 512 而无法打开的问题；上限提高到 2048，单资源解压上限仍为 2 MiB。
  Fix long EPUBs failing to open above 512 entries or chapters; raise the limit to 2048 while retaining the 2 MiB uncompressed resource limit.

- 图书阅读：支持 TF 卡或内置存储的 UTF-8/GBK TXT 与纯文本 EPUB，目录、逐书续读、字号、手势翻页及默认关闭的实验晃动翻页。
  Read UTF-8/GBK TXT and text-only EPUB from TF or internal storage, with a TOC, per-book resume, font sizes, gestures and optional experimental shake-to-turn.
- 图书管理：增加拼音/首字母/英文搜索、来源筛选、名称/最近阅读排序、详情，以及分别确认的单本/批量删除和清进度。
  Add pinyin/initials/English search, source filters, name/recent sorting, details and separately confirmed single/batch deletion or progress reset.
- WiFi 传书：支持设备热点和已有网络、触屏/网页配网、连接与网址二维码；网页管理当前存储，支持确认替换、取消和重试；停止后返回进入前的位置。
  Transfer over the device hotspot or an existing network, with touchscreen/web provisioning and connection/URL QR codes. Manage current storage in the browser, confirm replacements, cancel or retry uploads, and return to the entry location on stop.
- 可靠性：处理保存失败与部分成功重试、中文文件名和覆盖中断恢复；修复显示欠载后相位队列残留导致的死锁；检测 TF 失效后停止相关消费者并回退字体，插回后需显式重挂。
  Handle save failures, partial-operation retries, Chinese filenames and interrupted replacements. Fix a display queue deadlock after underrun; stop affected consumers and fall back fonts on TF loss, requiring explicit remount after reinsertion.
