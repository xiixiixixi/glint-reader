# Glint（微光）

Glint は MindReset の電子ペーパー端末 Read Pico 向けのコミュニティ製ファームウェアです。端末に表示されるコードを読み取ると、自分の微信読書（WeRead）の本棚が開きます。本をカードにダウンロードしておけば、外出先でもオフラインで読めます。起動時に前足を上げている黒猫は、休眠すると片目を開けたまま丸くなります。

[ブラウザからインストール](https://xiixiixixi.github.io/glint-reader/) · [オフライン用のファイル](https://github.com/xiixiixixi/glint-reader/releases/latest) · [インストール手順（中国語）](docs/INSTALL.md) · [English](README.en.md)

## 最初の一冊を読む

1. Read Pico 用の Glint をインストールします。ホームの「传书配网」から Wi-Fi に接続します。
2. 「微信读书」を開き、画面のコードをスマートフォンの微信読書アプリで読み取ります。本棚から本を選び、microSD カードにダウンロードします。
3. ダウンロード済みの本はオフラインで読めます。再接続すると、読書位置と時間を微信読書へ送れます。自分で追加した EPUB や TXT は「本地图书」から開きます。これらの本の読書位置は端末に保存されます。
4. カードを入れたまま「设置 → 字体 → 下载完整字库」を開くと、端末から Wi-Fi 経由で中国語の完全版フォントをダウンロードできます。[フォントの配布・導入手順](sdcard/README.md)

ホームの「云端今日阅读」はアカウントの一日の読書時間、「本机阅读同步」はこの端末からの送信状況です。「待开通统计」と表示された場合は、同じ微信読書アカウントで統計機能を有効にしてください。[微信読書の設定案内](components/weread/README.md)

Glint は MindReset のファームウェアを基に開発されています。微信読書クライアントは CrossMux のプロトコル情報を参考にした独自実装です。[原版ファームウェア](https://github.com/MindReset/read_pico_firmware) · [微信読書実装のクレジット](components/weread/README.md) · [Glint のサポート](SUPPORT.md)
