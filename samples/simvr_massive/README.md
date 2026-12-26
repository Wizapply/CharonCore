# SIMVR MASSIVE（`assets/scenes/simvr_massive.xml`）の生成

6 軸の電動モーションプラットフォーム SIMVR MASSIVE（型番 WPMV2001BK）の見本。機構は Chrono の拘束と
計算式だけで組んである。`samples/` はエンジンのビルドにも実行にも使わない。

```bash
cd samples/simvr_massive
python massgeom.py            # 設定値と CAD の差、仕様表の範囲・速度・加速度とシリンダの上限の照合
python gen.py                 # シーン文書 → assets/scenes/simvr_massive.xml
python verify.py              # 頭の無いバッチ実行で仕様表の数値と照らす（assets を build へ写した後に）

# 見た目を CAD から作り直すとき（FreeCAD 1.1 と、pip install manifold3d trimesh numpy scipy networkx）
"C:/Program Files/FreeCAD 1.1/bin/python.exe" cad_tess.py WPMV2001BK.igs cad.npz    # 約 45 秒
python meshes.py cad.npz      # → assets/models/simvr_massive/*.glb
```

元の CAD（`WPMV2001BK.igs`、90 MB、2026-12-25 の 2 回目に受け取ったもの）と `cad.npz` はリポジトリに入れない。

| ファイル | 中身 |
|---|---|
| `massgeom.py` | 寸法・性能・仮定の**唯一の定義**、逆運動学 |
| `cad_tess.py` | IGES の全部の部品（490 個・面 20,582 枚）を三角形にする。面だけに分解された部品も縫い合わせて拾う（FreeCAD の Python で動かす） |
| `meshes.py` | CAD のレイヤと面の数で部品を見分け、土台 / 天板 / シリンダ / ロッドに分けて .glb にする。`--mass` で質量の見積もり |
| `motion.txt` | 制御器 `motion`: 動かし方（手動 / 順送り / 正弦 / 合成波 / 外部 = 共有メモリ）→ 姿勢の指令 `var:cmd_<軸>`（m, rad） |
| `massive.txt` | 制御器 `massive`: 指令 → 追従遅れ → 逆運動学 → シリンダ 6 本、計測（姿勢・シリンダの伸びは共有メモリへも出す） |
| `verify.py` | 仕様表との照合 |
| `massive_shm.py` | 共有メモリから Python で動かす見本（`../shm/charon_shm.py` を使う。標準ライブラリだけ） |
| `verify_events.py` | Windows / Linux の Release 版を独立した設定・ポート・共有メモリで起動し、イベントから Python を操作する試験 |

## 値の出どころ

| 値 | 出どころ |
|---|---|
| B 点の円 1225.6 mm・P 点の円 670.4 mm・中立の高さ 480.8 mm・シリンダ 580.8〜780.8 mm | 実機の制御の設定値 |
| 点の角度（B: 頂点から ±3.067°、P: 辺の真ん中から ±5.261°）、床からの高さ、見た目 | CAD |
| 並進 ±90 mm・100 mm/s・5 m/s²、回転 ±20°・20°/s・650°/s²（ヨー 600）、アクチュエータ 100 mm/s・5000 mm/s²・2790 N/本、追従遅れ 50 ms、90 kg | 公開の仕様表 |

設定値と CAD の継手の位置の差は 1.2 mm 以下、中立のシリンダ長の差は 0.07 mm。設定の 580.8〜780.8 mm は CAD の
ピストンが筒の中で動ける 573.3〜781.3 mm に収まる。

脚の番号（`act1`..`act6`）は実機のアクチュエータの番号で、上から見て右前から時計回りに 3・2・5・4・1・6。

## 仮定（`massgeom.py` の定数）

- 点の角度: 設定値の表（`getDefaultBaseAngles()` / `getDefaultTopAngles()`）が無いので CAD から。
- 前 = 三角の土台の頂点の側（製品の写真で、乗る人のつま先の向き）。
- 質量の配分: シリンダ 6.79 kg・ロッド 3.27 kg は CAD の体積と密度から、天板 12 kg は見積もり、残りを土台に。
- 天板の重り 200 kg（仕様表の消費電力の条件）は鋼の板。要らなければ物 `payload` を消す。質量は Inspector で変えられる。
- 天板の前を示す矢印は CAD に無いので補った。ほかの見た目は全部 CAD の部品。

## 動かし方（制御盤）

- **手動** / **1 軸ずつ順送り**（範囲の 95%、1 軸 10 秒）/ **正弦** / **合成波**（全軸同時）。
- 正弦の振幅は、その周波数で仕様表が許す最大（範囲・速度・加速度のいちばん厳しいもの = 仕様表のグラフ）に対する %。
  いまの上限は `scope:sine_limit`、効いている制限は `scope:sine_limit_by`（1 = 範囲、2 = 速度、3 = 加速度）。
- 追従遅れ 0 ms で理想の動き。
- 組み合わせてストロークが足りなければ、姿勢を丸ごと中立へ向けて縮める（`scope:scale_pct`）。シリンダの速度が
  足りなければ 6 本を同じ割合で遅らせる（全軸同期）。合成波は強さ 0.3 なら縮小も速度の制限も掛からない。
- シーンの中の別の式から動かすなら制御器 `motion` を無効にして `var:cmd_*` に書く。

## イベントから Python を自動起動する

Release ビルド後、プロジェクト直下から実行する。初回に実行先の OS 上で設定を作る。
`config` は現在の Python とスクリプトの絶対パスを書き、既存ファイルは上書きしない。

Windows（PowerShell）:

```powershell
cd build
python ..\samples\simvr_massive\massive_shm.py config simvr_auto.json
.\Release\CharonCore.exe --config simvr_auto.json
```

Linux（単一構成のビルド）:

```bash
cd build
python3 ../samples/simvr_massive/massive_shm.py config simvr_auto.json
./CharonCore --config simvr_auto.json
```

Linux ではエンジンと Python から同じ `/dev/shm` が見える必要がある。実行ファイルは絶対パスで登録し、
別のプロセスグループに移るデーモンは使わない。Windows で生成した設定ファイルは Linux 側で作り直す。

次回からは `build` で最後の 1 行だけ。専用設定はローカル接続限定で、ブラウザなしでも実行する。
映像は `http://127.0.0.1:8080/cam0/`。通常の `config.json` を使う場合は `eventCommands` 節を
コピーして `sharedMemory.enabled = true` にし、`--scene simvr_massive` で起動する。

シーン全体に `massive_commands` が付いている。開始時は `massive_roll` が 1 回発火する。
下表は通常の `config` で作った設定。`config ... --emu` では開始時の `massive_roll` も `emu` を実行する。
⚡ イベントエディタでこのイベントを開くと、「メッセージを受けたら」の ▶ から次の操作を実行できる。

| 名前 | Python の操作 |
|---|---|
| `massive_roll` | `sine roll 0.3 10`（0.3 Hz、±10° を 20 秒、終了後は中立保持） |
| `massive_demo` | `demo`（上下・ロールとピッチ・複合姿勢を順に実行し、中立保持） |
| `massive_home` | `home`（中立へ戻して保持） |
| `massive_release` | `release`（制御盤へ戻す。既定は順送り） |
| `massive_emu` | `emu`（WIZMO からの接続を待つ） |

開始時の動作を変えるには「開始」の線を別の「登録コマンドを実行」につなぎ替えて保存する。
自動起動だけをやめるには開始の線を外す。周波数や振幅は設定の `eventCommands.simvr_massive.massive_roll`
の末尾で変更して本体を再起動する。登録なしでは Python は起動せず、通常の制御盤が動く。
別の登録コマンドを実行すると前のコマンドは終了する。停止・Reset・シーン切り替えでも終了し、
Reset では再び開始イベントが発火する。共有メモリの値は停止だけでは消えない。
手動で別の Python から操作する前に、▶ で `massive_home` または `massive_release` に切り替え、
二重に指令を書かないようにする。

詳細は[登録コマンドの実行](../../docs/dev/events.md#登録コマンドの実行)。
動作確認は `samples/simvr_massive` で `python verify_events.py`（Linux は `python3 verify_events.py`）。
ビルド先が `build` 以外の場合は第 1 引数にそのディレクトリを指定する。試験は専用のエンジンを
起動し、最後に強制終了して、起動した Python も止まることを調べる。

## WIZMO から接続する（MASSIVE KV・EMU モード）

`massive_shm.py emu` は、WIZMO から **SIMVR MASSIVE KV（200 mm、シリアル `EMU`）** として見える。
WIZMO を使うアプリ → UDP → `massive_shm.py` → 共有メモリ → シーンの順で動く。
受信側は Python 標準ライブラリのみ。実機への誤接続を避けるため、送信側はシリアル `EMU` を指定する。

**自動起動**（`build` で実行。設定を作るのは初回のみ）:

```powershell
python ../samples/simvr_massive/massive_shm.py config simvr_emu.json --emu
.\Release\CharonCore.exe --config simvr_emu.json
```

Linux は `python3` で設定を作り、`./CharonCore --config simvr_emu.json` で起動する。
**手動起動**は共有メモリを有効にし、`simvr_massive` をシミュレートしてから
`python ../samples/simvr_massive/massive_shm.py emu` を実行する。自動起動と手動起動は併用しない。
別の端末で `python ../samples/simvr_massive/massive_shm.py status` を実行すると、
`EMU waiting` / `connected` と実測値が見える。

**送信側の例**（`wizmo` パッケージと DLL / 共有ライブラリのある環境で、受信側の起動後に実行）:

```python
import time
import wizmo

with wizmo.wizmo(True) as wm:
    wm.starter("", assign="EMU")
    if not wm.wait_ready(10) or wm.get_serial_number() != "EMU" or wm.get_device() != wizmo.wizmoDevice.SIMVRMASSIVE_KV:
        raise RuntimeError("MASSIVE KV emulator not connected")
    wm.axis_processing_mode(wizmo.wizmoAxisMode.Manual)
    wm.speed_gain_mode(wizmo.wizmoSpeedGain.Manual)
    p = wizmo.wizmoPacket()
    p.axis1, p.axis2, p.axis3 = 0.48, 0.50, 0.52
    p.axis4, p.axis5, p.axis6 = 0.54, 0.56, 0.58
    wm.packet_update(p)
    time.sleep(5)
```

- `Manual` は Axis1～6 を実機の脚番号順に指定する。`0 / 0.5 / 1` は `580.8 / 680.8 / 780.8 mm`。
  DLL 側で脚角度の制限と量子化が入る。`strokeN_mm` はモデルの中立長（約 681.378 mm）からの差なので、
  `0.5` で約 −0.58 mm を示す。`GlobalPose` / `LocalPose` も DLL が計算した脚指令をそのまま受ける。
- 既定は同じ PC からの接続のみ。別 PC からは信頼できる同一サブネットで `emu --peer 192.168.1.20`
  のように **送信側** の IPv4 アドレスを指定する。UDP 33551（受信側）・33552（WIZMO 側）の競合と
  ファイアウォールを確認する。送信元 IP の制限だけで通信の認証はない。
- 有効な指令が 3 秒届かないと中立へ戻り、再接続を待つ。`home` で受信を終了して中立、`release` で制御盤へ戻る。
  `origin_mode(True)` は WIZMO の乗降位置（全軸 0.03）で、中立とは異なる。
- DLL なしの試験はエンジンと WIZMO を停止し、`samples/simvr_massive` で `python verify_events.py --emu`
  （Linux は `python3`）。専用エンジンを起動し、ループバックで探索・不正電文・6 本の動作・切断・再接続を確認する。

## 動かし方（共有メモリから Python で）

制御盤の動かし方のほかに「**外部（共有メモリ）**」モードがある。エンジンの設定
`sharedMemory.enabled = true` で起動し、このシーンを読み込んでシミュレートしていれば、
`massive_shm.py`（`../shm/charon_shm.py` = 標準ライブラリだけの読み書きの口）から動かせる。

```bash
cd samples/simvr_massive
python massive_shm.py demo               # 中立 → 上下の正弦 → ロール + ピッチ → 四隅 → 中立
python massive_shm.py pose 0 0 40 8 0 0  # 上下 +40 mm・ロール +8° を保持（mm, mm, mm, 度, 度, 度）
python massive_shm.py sine heave 0.5 40  # 上下・0.5 Hz・振幅 40 mm（20 秒）
python massive_shm.py status             # 実測の姿勢・シリンダの伸び・縮小率
python massive_shm.py release            # 制御盤の動かし方へ戻す
```

- **指令**: `shm:ext_on = 1` で制御盤を無視して外部指令に切り替わる（`0` で戻る）。
  `shm:ext_surge_mm` / `ext_sway_mm` / `ext_heave_mm`（±90 mm）・
  `shm:ext_roll_deg` / `ext_pitch_deg` / `ext_yaw_deg`（±20°）は中立からの変位。
  書きっぱなしでよい（チャンネルは値を保つ）。速度・加速度の上限とストロークの縮小は
  エンジン側（`motion_limit`・`hexa_shrink`）が掛けるので、ステップ指令でもなめらかに動く。
- **読み取り**（エンジンが値変わったときだけ書く）: `shm:pose_<軸>_mm` / `pose_<軸>_deg`（実測の姿勢）、
  `shm:stroke1_mm`..`stroke6_mm`（シリンダの伸び、脚 1..6 = 実機の番号）、`shm:scale_pct`（縮小率）。
  `status` はこのほかフレームの天板の高さも出す。
- **web モードは既定で視聴者がいないと止まる**（`scene.idleWhenUnwatched`）。ブラウザを開くか、
  `config.json` の `scene.idleWhenUnwatched = false` にして常時回す（window / stream モードは常時）。
- 確認（ Windows 実機）: `demo` 一巡、`pose` の保持（実測 +40.0 mm・+8.00°）、`sine`、
  `release` で制御盤の順送りへ戻ること、バッチ実行（共有メモリ無し）では指令 0 で動くこと。

## 確認（Windows、重り 200 kg）

- 正弦（6 軸 × 0.1・0.2・0.5・1・2・5・10 Hz、振幅 100%）: 片振幅の実測は仕様表の上限の 100.0%、追従遅れは
  50.0 ms、シリンダの力は機械推力の 39% 以下。
- 順送り: 並進 ±85.5 mm・回転 ±19°、シリンダは最大 77 mm/s、遅れを除いた指令とのずれは 0.09 mm・0.02° 以下。
- 合成波 0.3: 縮小なし、シリンダは最大 71 mm/s。0.6 では速度の上限に掛かり、最大 8.4 mm・2.4° 遅れる。
- 最大伸縮速度: どの動かし方でもシリンダの伸び縮みは 100.0 mm/s 以下（`check:cyl_speed` が見張る）。
- 手動で 6 軸を全部端にすると、姿勢は約 30% に縮んでストロークの中に収まる。
- 実時間 1.00 倍・60 fps。制御盤の手動 / ピッチの向きをブラウザで確認。

## 入れていないもの

- 実機内部の更新周期 20 ms、モーターの電流や発熱、シーン側のピボット指定（回転の中心は P 点の面の中心）、
  部品どうしの当たり。EMU は MASSIVE KV 200 mm 専用。速度・加速度の応答はモデルによる近似。
- HMD（`CharonCore xr simvr_massive`）は未確認。
