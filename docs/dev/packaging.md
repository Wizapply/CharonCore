# 配布（シーンを exe のフォルダにまとめる。`tools/package/`）

```bash
python tools/package/package_app.py hexapod --zip      # samples/hexapod/package.toml の設定で
python tools/package/package_app.py mechanisms         # 設定の無いシーンは名前だけで
```

Release でビルドしてから実行する。要る物: PyInstaller（`pip install pyinstaller`）・Visual Studio の再頒布フォルダ・
GStreamer・Python 3.11 以降。出力は `dist/<name>/` と `dist/<name>_<版>.zip`（`dist/` は .gitignore 済み）。

## できる物

| 場所 | 中身 |
|---|---|
| `<name>.exe`・`launcher/` | 入口（PyInstaller）。エンジンをコンソール無しで起動し、終わるまで待つ。二重起動は断る |
| `simulator/` | `CharonCore.exe`（窓モード・カメラ 1 つ・127.0.0.1 だけで待ち受け）、DLL、VC++ ランタイム（隣に置く = インストール不要）、GStreamer、シーンが使う `assets/` だけ、`config.json`、実行の記録 `log.txt` |
| `samples/`・`README.txt`・`licenses/` | 見本の CSV、お客様向けの説明、同梱物のライセンス |

- **窓モード**を使う理由: ブラウザと映像のエンコーダーが要らず、エディタが無く、見ていなくても休まない。
  web モードは H.264 のエンコーダーの同梱と権利の確認が要るので、この道具では作らない。
- DLL は PE のインポート表を辿って集める（`package_lib.dll_closure`）。GPL の部品（x264 など）は入らない。
- ビルドした人のフォルダ名（Chrono の assert の `__FILE__` など）は、写すときに同じ長さの別の字へ変える。
- `assets/confidential/` を参照するシーンは止まる（地震体験は専用の `samples/earthquake/package.py`。共通部分は
  `package_lib.py`）。
- 最後に写しを**日本語と空白を含むフォルダで、開発環境の PATH と GStreamer の設定を外して**起動し、シーンが開くか・
  外の DLL を読んでいないか・ログの WARN / ERROR を確かめる（`--no-check` で省く）。

## 設定（`samples/<シーン>/package.toml`。全部省ける）

| キー | 意味（既定） |
|---|---|
| `name` | exe・フォルダ・zip の名前。英数字（シーン名から） |
| `title` / `description` | 窓と説明に出す名前 / exe のプロパティの製品名 |
| `scene` / `mode` | 起動するシーン（設定のあるフォルダの名前）/ `window` か `xr`（window） |
| `version` | 版（`src/core/Versions.h` の番号） |
| `icon` | `.ico`（Charon のロゴ `src/app/charon.ico`） |
| `launcher` | 入口にする操作の窓の Python（無ければ起動だけ）。例 `samples/hexapod/csv_player.py`: `sys.frozen` のとき `engine_launcher` の `settings()`・`free_port()`・`start()` を使う |
| `readme` | 説明の文面。`{title}` `{name}` `{version}` が入る `.txt` か、`text(**values)` を持つ `.py` |
| `samples` | `assets/data/` から `samples/` へ写すファイル |
| `assets` | 自動で見つからない物（文書にパスで書いていない物）の glob。`assets/` からの相対 |
| `[config]` | `config.json` に重ねる値。例: `[config.window]` の `width` / `height` = 始めの窓の大きさ（配布版の既定は 1280×720。描画は `video` の 1920×1080 のまま）、`jointLines` = ジョイントの線（配布版の既定は非表示） |

シーンの参照は、XML の属性に書いたパスと `scene="名前"`、式の `use "lib/…"` を辿る。別の所で名前を組み立てて
読む物は `assets` に書く。

## アイコン

`src/app/charon.ico`（`web/logo.png` から 16〜256 px の 9 サイズ）を `src/app/CharonCore.rc.in` で `CharonCore.exe` に
入れる（版は CMake が `Versions.h` から埋める）。GStreamer の窓は無地のアイコンなので、`VideoStreamer.cpp` が窓を
見つけたときに同じ物を付ける。

## 渡す前に

- 署名はしていないので、初回に Windows の SmartScreen の確認が出る。出さないにはコード署名証明書が要る。
- ライセンス（GStreamer は LGPL）を `licenses/` ごと渡す。
- グラフィックスの違う PC で一度起動する（この道具の確認は、作った PC の GPU でしか見ていない）。
