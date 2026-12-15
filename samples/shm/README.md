# 共有メモリの見本（Windows / Linux）

Charon の共有メモリ（`src/shm/`）を外のプログラムから読み書きする見本。並びと約束の唯一の
定義は `src/shm/ShmLayout.h`。

## エンジン側

`config.json` の `sharedMemory.enabled` を `true` にして起動する（名前の既定は `CharonCore`。
Windows は名前付きのファイルマッピング、Linux は `/dev/shm/CharonCore`）。

- **チャンネル** = 名前付きの値（double）。制御器の信号 `shm:<名前>` で読み書きする
  （センサ = 外が書いた値、アクチュエータ = 外へ出す値）。外のプログラムも同じ名前で読み書きする。
- **スナップショット** = 全チャンネルの値を同じステップの組として写したもの。エンジンが物理の
  ステップごとに書く。時刻と値などをずれずに読むときはこちら（`get` を並べると、間にエンジンが
  進むことがある）。
- **フレーム** = シーンの物の状態（名前・番号・位置・姿勢の四元数・速度・角速度）と、シーン名・
  シミュレーション時刻・モード。エンジンが物理のパスごとに書く。

見本のシーンは `assets/scenes/shm_demo.xml`（腕の目標角と箱の高さを外から動かす）。

## Python（標準ライブラリだけ）

```
python samples/shm/charon_shm.py set arm_target 0.8
python samples/shm/charon_shm.py get arm_angle
python samples/shm/charon_shm.py snapshot arm_angle hover_height   # 同じステップの組
python samples/shm/charon_shm.py watch 20
```

モジュールとして: `from charon_shm import CharonShm`（使い方は先頭の docstring）。

## C++（shm_tool）

`src/shm/` の 2 ファイルだけでビルドできる（Chrono も Filament も要らない）。

```
cmake -S samples/shm -B build-shm
cmake --build build-shm --config Release
build-shm/Release/shm_tool list          # Linux は build-shm/shm_tool
build-shm/Release/shm_tool set arm_target -0.5
build-shm/Release/shm_tool snapshot arm_angle hover_height
build-shm/Release/shm_tool bodies
```

`shm_tool --name test host 30` はエンジンの代わりに領域を作ってフレームを書き続ける試験用の
持ち主（`echo_in` に書いた値の 2 倍を `echo_out` に返す）。エンジン無しで読み手を試せる。

## 約束（要点）

- チャンネルは消せない（エンジンが領域を作り直すまで残る）。エンジンは起動するたびに空の表から
  始める。読み手はエンジンが閉じた（`ownerAlive` = 0）・作り直した（`epoch` が変わった）ら
  開き直して名前を引き直す（Python の `CharonShm` と `shm_tool watch` は自動でやる）。
- 1 つのチャンネルの書き手は 1 か所に（2 か所が書くと後の方が勝つ）。
- 同じ名前でエンジンを 2 つ起動すると、後の方は共有メモリ無しで走る（ログに理由）。
