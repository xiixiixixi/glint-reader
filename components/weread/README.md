# weread 微信读书

微信读书客户端：协议核心、平台无关的流程、卡上缓存、设备侧联网与后台任务。
WeRead client: protocol core, portable flows, on-card cache, device networking and the worker task.

## 功能 / Features

- 扫码登录（二维码显示在墨水屏上）。/ QR login with the code on the e-ink screen.
- 云书架，整本下载到 `/sdcard/books`，用原厂阅读器阅读。/ Cloud shelf, whole-book download to `/sdcard/books`, read with the stock reader.
- 自动上传阅读进度与阅读时长。/ Automatic upload of progress and reading time.

## 使用 / Usage

「云端今日阅读」读取微信读书账户按北京时间计算的今日总量。若显示「待开通统计」，可登录同一微信读书账号，到官方页面的「快速配置」开通阅读统计所需的接口密钥。小纸会在刷新时读取该账号的现有授权。[微信读书官方技能页](https://weread.qq.com/r/weread-skills)

“Cloud reading today” uses the WeRead account’s total for the current Beijing date. If the card indicates that statistics need activation, use Quick Setup on the official WeRead skills page with the same account. The device uses that account’s existing authorization on refresh. [Official WeRead skills](https://weread.qq.com/r/weread-skills)

1. 在「传书」页选择已有的 Wi-Fi 完成配网（密码保存在设备上）。/ Pick your Wi-Fi on the Transfer page.
2. 打开「微信读书 WeRead」页，用微信读书 App 扫码。/ Open the WeRead page and scan with the WeRead app.
3. 在书架上选择一本书。已下载的轻点直接打开；没下载的弹出下载框（长按任何书可看「打开阅读 / 重新下载」）。
   / Tap a book on the shelf: downloaded books open at once; others show the download panel
   (a long press on any book opens its panel).
4. 从微信读书下载的书在翻页和退出阅读器时会记录进度与时长。有网时自动同步。
   / The reader records progress and time on page turns and when closing a WeRead book, and syncs when connected.

## 结构 / Layout

| 文件 / File | 作用 / Role |
|---|---|
| `wr_crypto.c` `wr_proto.c` `wr_text.c` `wr_parse.c` | 纯逻辑，主机可测 / Pure logic, host-testable |
| `weread_client.c` | 登录、续期、书架、取章、上报；传输与时钟由平台注入 / Flows with injected transport and clock |
| `wr_store.c` | 卡上 TXT、章节索引、待上传表 / Card TXT, chapter index, pending reports |
| `weread_net.c` | Wi-Fi、对时、HTTPS、会话存 NVS / Wi-Fi, time sync, HTTPS, NVS session |
| `weread_worker.c` | 后台任务与对外接口 / Worker task and public API |

线程约定：后台任务只联网与算内存，所有 TF 卡读写都在界面线程（这份固件的文件系统不可重入）。
Threading: the worker task only networks and computes; every TF card access stays on the UI thread because the firmware's filesystem is not reentrant.

## 在电脑上验证 / Verify on a computer

试读或下载前，将 `BOOK_ID`（书号）设为你要打开的微信读书书号。

```sh
cd components/weread/host
make test          # 用内置合成样本运行单元测试 / unit tests with synthetic fixtures
make test-asan     # 带 AddressSanitizer / under AddressSanitizer
make cli           # 构建 weread_cli（需要系统 libcurl）/ build weread_cli (needs system libcurl)
./build/weread_cli anon "$BOOK_ID" 1          # 不登录，取一章免费试读 / fetch a free preview chapter without login
./build/weread_cli login                   # 终端里显示二维码；会话存 ~/.weread/session / QR in the terminal; session in ~/.weread/session
./build/weread_cli shelf                   # 列出书架 / list the shelf
./build/weread_cli book "$BOOK_ID" --count 5 # 下载前 5 章到 /tmp/weread_books / download chapters to /tmp/weread_books
```

命令行工具与设备共用同一份客户端、缓存与协议代码。/ The CLI runs the same client, cache and protocol code as the device.

## 许可 / License

协议事实参考了 CrossMux（MIT），许可全文见 `LICENSE_CROSSMUX`；本目录代码为独立实现。
Protocol facts follow CrossMux (MIT); see `LICENSE_CROSSMUX`. The code here is an independent implementation.
