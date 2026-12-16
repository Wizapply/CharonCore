# 地震体験シーン（`assets/scenes/earthquake.xml`）

分譲マンションの 1 室を、CSV の地震波形（加速度）どおりに揺らして、家具が滑る・倒れる・
棚の物が落ちるのを室内から体験するシーン。エンジンのビルド・実行には使わない
（シーンとモデルを作るスクリプト）。

## ライセンス付きのデータ（コミットしない）

部屋のモデルは購入したアセットパック（`ConfidentialAssets/JP_Apartment/`、Unity 用）で、
**リポジトリには入れない**。そこから作る次の 3 つも派生物なので入れない
（どれも `.gitignore` 済み。スクリプトで作り直せる）:

| パス | 中身 |
|---|---|
| `ConfidentialAssets/` | 元のデータ（FBX・テクスチャ・Unity のシーン） |
| `assets/confidential/jp_apartment/*.glb` | 変換したモデル（部屋 1 個 + 家具 約 80 個、計 約 15 MB） |
| `assets/scenes/earthquake.xml` | シーン文書（家具の配置 = パックのデモシーンのレイアウトを含む） |

入れてよいのは、このフォルダのスクリプトと、合成した波形（`assets/data/quake_sample.csv`）・
音（`assets/audio/quake_rumble.wav`）。

## 作り方

Python 3 + numpy + Pillow（FBX は自前の読み手。Blender も FBX SDK も要らない）。

```
py -3.14 samples/earthquake/gen_wave.py        # 仮の地震波形と揺れの音
py -3.14 samples/earthquake/probe_env.py       # 室内の環境マップ（反射プローブ → パノラマ）
py -3.14 samples/earthquake/sky_hdr.py assets/env/haze_sky.hdr   # 窓の外の空
py -3.14 samples/earthquake/build_scene.py     # モデル（.glb）とシーン文書
```

`probe_env.py` は EXR を読むのに Filament 付属の `mipgen` を使う（`build/CMakeCache.txt` の
`FILAMENT_ROOT` から探す。無ければ `--mipgen`）。ライト・露出・色だけを変えたときは
`build_scene.py --no-glb`（モデルを書かずシーン文書だけ作り直す）。

そのあとエンジンをビルドし直す（`assets/` が `build/assets/` へコピーされる）か、
`assets/confidential/`・`assets/data/`・`assets/scenes/earthquake.xml`・
`assets/audio/quake_rumble.wav` を `build/assets/` の同じ場所へコピーする。

| ファイル | 役目 |
|---|---|
| `gen_wave.py` | 合成の地震波形（気象庁の強震波形 CSV と同じ書式）と揺れの音。計測震度を指定できる |
| `probe_env.py` | 作者が焼いたリビングの反射プローブ（6 面の EXR）→ 室内の環境マップ `assets/confidential/jp_apartment/room_env.hdr`（コミットしない） |
| `sky_hdr.py` | 窓の外に見える空のパノラマ `assets/env/haze_sky.hdr`（手続きで作る絵。コミットしてよい） |
| `build_scene.py` | Unity のシーンを読んで仕分け、モデルと `earthquake.xml` を書く。**仕分けの表（動く物・質量・当たり判定の箱の数）はこの先頭** |
| `scene_template.xml` | シーン文書の枠（物理・描画・カメラ・部屋のボディ・制御盤）。`{{…}}` に差し込む |
| `quake.txt` | 部屋を揺らす制御器の数式（加速度 → ウォッシュアウト → 部屋に掛ける力） |
| `unityyaml.py` / `unityscene.py` | Unity の YAML（シーン・プレハブ・.meta・.mat）の読み手と、シーンを平らにする処理 |
| `fbxread.py` | FBX の読み手（バイナリ 7.x と ASCII 6.1） |
| `glbwrite.py` | メッシュ + Unity の Standard 材質 → .glb（テクスチャの縮小・金属 / 粗さ / 遮蔽の詰め直し） |
| `collision.py` | メッシュ → 当たり判定の箱（格子から欲張り法・上下の輪切り・外接箱・躯体の面ごとの板）と、箱どうしのめり込みの深さ |

## 操作（Space でスタート・S でリセットして待機）

シミュレートを始めると**揺れずに待つ**（制御盤の「地震」スイッチ = `param:start` の既定が 0）。
待機中は画面を薄暗くして真ん中にロゴを出す（Canvas `standby` = 頭の前に付いてくる板なので HMD にも
出る。ロゴは `assets/textures/wizapply_logo.png`）。

| キー | 動き |
|---|---|
| **Space** | スタート。待機中だけ効き、波形の最初から揺らす（揺れている間の Space は無視）。幕とロゴが消える |
| （自動） | 波形を最後まで流したら、終わってから 3 秒で S と同じく最初の状態へ戻して待機（`quake.txt` の `fin`。視点の位置合わせはしない） |
| **S** | 部屋と家具を全部置いた場所へ戻して（Reset）待機。揺れは止まり、幕とロゴが戻る（WIZMO は中立へ） |

ブラウザの映像のページ（シミュレート中）・Window モードの窓・制御盤の単独ページのどれで
押してもよい。しくみはエンジンの組み込みではなく `quake.txt` の先頭の式: キーを押した回数を
センサ `key:space` / `key:s` で読み、増えた瞬間（`key:space > delay(key:space)`）で状態
（`param:start`）を切り替え、S ではアクチュエータ `scene:reset` で Reset を頼む（ブラウザの
Reset と同じ = 置いた姿勢へ戻し、制御器も時刻 0 から）。同じ S でアクチュエータ `xr:recenter` も立て、
HMD（OpenXR モード）の**視点の位置合わせ**をする: その瞬間の頭の水平位置と向きを、椅子の視点
（cam0 の pos と yaw）に合わせる（エンジンは自分からは合わせない = 合わせるタイミングを変えるなら
この 1 行を直す。イベントのアクション 🥽「XR の視点を合わせる」でも同じことができる）。Quest の座標の原点はプレイエリアの中心なので、合わせないと座った場所が中心から離れて
いるぶん視点がずれる。体験者を座らせて正面を向いてもらってから S を押す。高さは実際の頭の高さの
まま。幕は `ui:standby:dim.visible = 1 - on`
（揺れている間だけ隠す）。待機中は `scene:freeze = 1 - on` で動く物を全部その場で止める（止めないと
棚の箱や瓶が接触の計算の解き残しで細かく震え続ける）。状態は制御盤のスイッチそのものなので、スイッチを手で入れ切りしても
同じ（ただしスイッチは家具を元に戻さない）。キーを変えるなら `quake.txt` の `key:` の名前を
替える（小文字の英数字と _。`enter` `escape` `left` など）。車両のあるシーンでは Space / S は運転
（ハンドブレーキ / ブレーキ）にも使われるが、このシーンには車が無いので関係しない。HMD
（OpenXR モード）のコントローラのボタンには割り当てていない（キーボードか制御盤で操作する）。

## 物がぶつかったときのガシャン（イベント crash）

強くぶつかった（倒れた・落ちた）物から「ガシャン」と鳴らす。エンジンの組み込みではなく
**イベントアセット `crash`**（⚡ onCollision → 🔊 playAudio）で、ノードエディタで変えられる:

- `onCollision` の `minforce="30"` = 鳴らす最小の接触力 (N)。地震 70 秒の回数の目安（測った値。
  物理の結果は回ごとに少し違う）: 床・壁に当たったのは 30 N 以上で 20 回・60 N 以上で 12 回・
  150 N 以上で 5 回、家具どうしを含めると 30 N 以上で約 80 回・60 N 以上で 50〜200 回（本震の 10 秒ほどに集中）。
  うるさければ上げる。
- `playAudio` の target -1 = 触れた相手。イベントは部屋と全部の動く物に付けてあり、相手に付いた音源
  `crash_<物>` が鳴る = 床・壁に当たれば落ちた物の位置で鳴り、家具どうしなら両方が鳴る（部屋には
  音源が無いので部屋の側は鳴らない）。
- 音源は動く物ごとの 3D の音（`<audiosource name="crash_<物>" group="crash">`、`build_scene.py` が
  書く）。重い物ほど低く鳴らす（`pitch` = (5 kg / 質量)^0.15 を 0.7〜1.4 に丸めた値）、音量 0.35
  （地鳴りに対して控えめ）、ドップラーなし、`playonawake="false"`（書かないと開始・Reset のたびに
  全部が一斉に鳴る）。
- **鳴らすのは揺れている間だけ**: `quake.txt` の `audiogroup:crash.volume = on * (t > 1.5)` がグループ
  crash の音量をまとめて 0 にする = S で部屋と家具を戻した瞬間・待機中・揺れ始めの 1.5 秒（止めて
  いた物を放して落ち着くときの接触）は鳴らない。
- 地鳴り（rumble）は床の加速度 350 gal で音量 1.5（以前は 1）。
- 音は `gen_wave.py` の `write_crash` が作る `assets/audio/quake_crash.wav`（合成。低いドスン +
  割れの破裂音 + 破片の高い鳴り、1.2 秒）。

確認（Windows 実機・窓モード）: 地震を流して音を WAV に録り、本震の間に破片の高い音の立ち上がりが
並ぶこと、Space で揺らし始めた瞬間と、揺れている最中の S で鳴らないこと。**HMD で聞いた感じは未確認**
（音量を変えた後）。

## 洗面所と風呂場を消す

椅子の席（cam0）から見えない洗面所（洗濯機・洗面台）と風呂場は、`build_scene.py` の `REMOVED_AREA`
（x −4〜−0.5、z 0〜5.5 m）で消している: 中心がこの範囲にあるまとまり（家具・設備・照明・扉。動く物は
99 → 85 体）と、頂点が全部この範囲にある躯体の三角形（床・天井・内壁）を落とす。廊下側の壁の面は
残る。洗面所の入口で開いていた扉（door03）は `CLOSE_DOORS` で閉めてある（空になった部屋が廊下から
見えないように）。戻すときは `REMOVED_AREA` を消して作り直す（`room.glb` も書き直すので `--no-glb` は
付けない）。



## 本物の地震波形に差し替える

`<control><table name="quake" file="…">` の CSV を替えるだけ。気象庁の強震波形
（前置き + `NS,EW,UD`、gal、`SAMPLING RATE= 100Hz`）はそのまま読める。他の書式は
`<table rate="…" time="…">` と列名（`quake.txt` の `table:quake.NS` など）を合わせる。
K-NET / KiK-net の記録は成分ごとの別ファイルなので、先に 3 列の CSV にまとめる。

向きの対応は `quake.txt`: 東西 EW → X、南北 NS → −Z、上下 UD → Y。

## 波形を外のプログラムへ（共有メモリ）

`config.json` の `sharedMemory.enabled` を `true` にすると、制御器 `quake` が CSV から読んだ値を
毎ステップ共有メモリのチャンネルへ書く（`quake.txt` の末尾。gain・スイッチ・ハイパスを掛けない
CSV の値そのまま、gal）: `quake.NS` / `quake.EW` / `quake.UD`・再生時刻 `quake.time` (s)・
長さ `quake.duration` (s)・再生中か `quake.playing` (0 / 1)。読み方は `samples/shm/`
（例: `python samples/shm/charon_shm.py snapshot quake.time quake.NS quake.EW quake.UD`）。
時刻と値を組で読むときは**スナップショット**（Python の `group()`、C++ の `readSnapshot`）を使う:
エンジンが物理のステップごとに全チャンネルを 1 つの組として写すので、ずれない（`get` を並べると、
間にエンジンが 1 ステップ進んで 10 ms ずれた組になることがある）。`quake.time` は列を読んだ
再生時刻（`table:quake.time`）。

### WIZMO（SIMVR）で揺らす

`quake_wizmo.py` が共有メモリの組を読み、WIZMO のモーションに直して送る（100 Hz）。WIZMO の
Python モジュールは `pip install` 済みの `wizmo` か、リポジトリ直下の `wizmo_python/`（`--wizmo-dir`）。

```
python samples/earthquake/quake_wizmo.py --dry-run   # 装置なし: 送る値を表示するだけ
python samples/earthquake/quake_wizmo.py --check     # +roll / +pitch / +heave を順に動かして向きを見る
python samples/earthquake/quake_wizmo.py --gain 0.3  # 実機（まず小さく）
```

- 揺れを視点（XR カメラ cam0、ヨー −170° = `--yaw`）から見た左右・前後・上下に直す。左右・前後は
  傾き（ロール / ピッチ ±1.0 = ±10° = ±0.5 G）、上下はヒーブ（±1.0 = ±0.3 G）。±1.0 で頭打ち。
  同梱の波形の最大は roll 0.88・pitch 0.99・heave 0.86（頭打ちなし）。
- 速度ゲインは Normal（全軸固定の速度）で、速度 0.5・加速度 0.1（`--speed` / `--accel`）。
- 装置が追えない速い成分は 2 次のローパスで落とす（傾き 2 Hz・ヒーブ 3 Hz。`--cutoff-*`）。
- 地震のスイッチが切れているときは中立。エンジンが居ない・シミュレートしていない（エディタ）
  ときは乗降位置（origin）で待ち、シミュレートが始まったら 1.5 秒のソフトスタートで動き出す。Ctrl+C で中立へ戻してから閉じる。
- **向き（符号）は実機で未確認**（SDK の `wizmoTest_mmap.py` に合わせた仮の値）。`--check` で見て、
  右へ揺れたとき左側が下がる・前へ揺れたとき後ろが下がる・上へ揺れたとき上がる、にならない軸は
  `--flip-roll` / `--flip-pitch` / `--flip-heave`。
- 制御盤の「揺れの倍率」（gain）は共有メモリに出ていないので効かない（CSV の値そのまま）。

## 顧客へ渡す（配布フォルダ）

```
python samples/earthquake/package.py [--zip] [--shm] [--fullscreen] [--simvr] [--no-gstreamer]
```

Release のビルドとシーンを作った後に回すと、`dist/earthquake/` に配布フォルダを作る（`dist/` は
.gitignore 済み = 購入したアセットのモデルが入るのでコミットしない）。中身:

- `CharonCore.exe` と、実際に読む DLL（Chrono・OpenSSL）
- `assets/`: earthquake の文書から辿ったファイル（モデル・環境マップ・波形・音・ロゴ・共通イベント）と、
  エンジンが必ず読むもの（*.filamat・web/・fonts/・地面の既定の絵）。他のシーンとモデルは入れない
- `gstreamer/`: 窓と音の出口に使うプラグイン 12 個と、それらと exe が読む DLL だけ（PE のインポート表を
  辿って集める = x264 などの GPL の部品は入らない）。`start*.bat` がこれを PATH の先頭と
  `GST_PLUGIN_SYSTEM_PATH_1_0` に入れる = 客先に GStreamer を入れなくてよい
- `config.json`（配布用の最小。AI のキーは書かない）、`start.bat`（`xr earthquake`。HMD が無ければ窓）、
  `start_window.bat`、`README.txt`（客先向けの手順）、`licenses/`、`vc_redist.x64.exe`（見つかれば）

`--fullscreen` は窓を全画面で始める（F11 / Alt+Enter で戻せる）。`--shm` は共有メモリを有効にする（WIZMO と組むとき）。
`--simvr` は SIMVR（WIZMO）の Python も入れる（`--shm` も入る）: `simvr/` に `quake_wizmo.py`・`charon_shm.py`・
`wizmo/`（`wizmo_python/wizmo` の Windows 用 = `__init__.py`・`wizmo.py`・`wizmo.dll`・`wizmo32.dll`）と `simvr.bat`
（`py -3` か `python` を探して `quake_wizmo.py --exit-with-engine` を回す。Python が無ければ理由を出して止まる）。
`start.bat` がエンジンより先に別の窓（「SIMVR」）で起動し、共有メモリができるのを待って揺れに付いていく。エンジンを
閉じると台を中立へ戻して終わる。客先の PC に Python 3 が要る（標準ライブラリだけで動く）。`start_window.bat` は起動しない。
全部で約 97 MB。**配布してよいかはアセットストアの EULA で確かめること**（.glb のまま入っている）。

確認（Windows 実機）: PATH を System32 だけにして `start_window.bat` を起動し、GStreamer の DLL と
プラグインが全部 `dist/earthquake/gstreamer/` から読まれる・待機画面（薄暗い画面とロゴ）が出る。
**他の PC（開発ツールの無い PC）と HMD では未確認**。

## しくみ

* **部屋**: 動かない物（躯体・建具・設備・壁の絵）を 1 つに焼いたモデル + 見えない
  当たり判定の箱（`<part visible="false" collide="true">`）を持つ、**重力を切った 100 t の
  剛体**。ジョイントは使わず、制御器が毎ステップ力を掛けて部屋ごと揺らす:
  `F = M ×（床の加速度 + 50 ×（速度の目標 − 速度）+ 625 ×（変位の目標 − 変位））`。
  加速度の項が波形そのもので、PD は家具の重さ・反力で目標からずれないように保つだけ
  （実機で目標とのずれ 0.1 mm 以下・傾き 0.004° 以下）。向きも PD のトルクで保つ。
  質量は文書の上限（100 t）で、`quake.txt` の `M` と揃える。
  * 以前は 世界 → 台 → 台 → 部屋 を 3 本の直動モータでつないでいたが、反復ソルバが
    重い鎖を解ききれず、シミュレート開始から約 1 秒で発散した（質量の上限 100 t に
    丸められて 3 体が同じ重さになっていたのも一因）。
* **加速度 → 床の動き**: 加速度を 2 回積分すると変位が流れていくので、2 次のハイパス
  （ウォッシュアウト、0.08 Hz・減衰比 0.7）を通す = 床の加速度は波形のうち 0.08 Hz より
  速い成分。同梱の波形で床の変位は最大 約 26 cm、終われば元の位置へ戻る。
* **家具**: 1 個ずつ剛体（質量は実物の目安）。当たり判定は見えない箱の組み合わせで、
  開いた棚は板ごとの箱（中に物が載る）、小物は外接箱。固定していない。原点（= 重心）は
  載り物（鉢の葉・掛け布団）を除いた本体の中心。
* **当たり判定の作り方**: 躯体（床・壁・天井）は面の向きごとの板（表は面の位置ぴったり、
  裏へ厚み）、設備（キッチン・壁の棚・ドア・浴槽など）はメッシュごとの格子から箱。
  `build_scene.py --report` が、置いた姿勢で箱どうしが 8 mm より深く重なる組を深い順に
  出す（重なりが深い物は始めた瞬間に押し出されて飛ぶ）。いま残るのは柔らかい物
  （クッション・枕）の外接箱と、浴槽の縁のシャンプー（格子 4 cm では縁の段を表せない）。
  家具の箱は体積の大きい順に上限（仕分けの表の数）までだが、**足（底に接する箱）は別枠で
  残す**: 脚は体積が小さいので、大きい順だけで切るとベッドの脚が 4 本のうち 1 本しか残らず、
  動いたとたんに枠の底まで沈んで見た目の脚が床に埋まる。`--report` の行の `incl. N feet` が
  足した数（ベッド 1・椅子 4 と 3・机 4 と 2・棚 2）。
* **カーテン**: パックのカーテン（窓の脇へ寄せて束ねた形が 8 枚）は部屋のモデルに焼かず、
  エンジンの布（`<cloth body="room">`）として書き出す。布は Chrono の FEA のシェル
  （`ChElementShellBST`）で、部屋に留めた上の辺はそのまま、部屋の加速度が慣性力として
  布を揺らす（本震で最大 約 0.4 m 振れる）。`build_scene.py` はメッシュの外接箱から
  置き場所・幅・高さ、材質から色、束の厚みからひだの深さを決め、窓の側と床に越えない面
  （`<plane>`）を置く（`CLOTH` と `CLOTH_WALL_GAP`）。見た目は色 1 つ + ひだで、元のメッシュと
  テクスチャは使わない。家具とは当たらない。主の物理とは別のスレッドで解くので、実時間比は
  変わらない（布 1 枚 1 回 3〜7 ms、8 枚を並行）。
* **物理**: 100 Hz（波形と同じ刻み）× 反復 30 回。接触 約 900 点で実時間 1.0 倍
  （ソルバ 約 7 ms / ステップ）。
* **制御盤**: 「地震を始める」（切って入れ直すと最初から。既定で入っている = シミュレートを
  始めると 3 秒後に初期微動）・「揺れの倍率」（震度は 2 log10(倍率) だけ変わる）・「上下動」。
  グラフは床の加速度・変位・速度。スコープには目標からのずれ `err_mm` と傾き `tilt_mdeg` も出る。
* **絵作り（室内の写真に合わせる）**: 光と映り込みは**室内の環境マップ**（`probe_env.py`）、
  窓の外は**別の空**（`<environment sky>`、`sky_hdr.py`）。屋外の空をそのまま光に使うと、壁に
  遮られずに部屋の中まで空の色で照らして天井まで青くなる。環境マップは平均の色を無彩色へ
  寄せ、下半分（床の側 = 天井を照らす向き）を明るく・薄くしてある（プローブのままだと天井が
  壁の半分以下の明るさの黄土色になる。床の照り返しのぶん）。太陽は Unity のシーンの向き
  （窓から差す低い日）で、室内の露出に合わせて 8000 lx（`--sun-lux`）。露出は f/4・1/60・
  ISO 400（EV 7.9）= 窓の外は白く飛ぶ。後処理は作者の Post Processing のプロファイルに
  寄せた（ACES・AO・ブルーム・床の映り込み = SSR・周辺光量落ち・少し暖かい色）と、やわらかい
  影（PCSS・4096）。値は `scene_template.xml` の `<visual>` / `<environment>`。
* **カメラ**: XR カメラ cam0 の 1 つだけ（OpenXR モード = `CharonCore xr earthquake` で HMD が
  使う）。部屋に載っていて（揺れを体ごと受ける）、ダイニングテーブルの手前の椅子（chair02_3）に
  座った位置・テーブルの方を向く（`pos="1.81 0 -0.74" yaw="-170" height="1.2"` = 座った目の高さ）。
  HMD は STAGE 空間なので実際の頭の高さで見る = 椅子に座って体験する。位置を変えるときは
  `quake_wizmo.py` の `VIEW_YAW_DEG`（`--yaw`）も同じ向きにする。エディタ（web モード）で開くと
  エディタカメラも XR カメラになる（編集はしづらい）。

## 同梱の波形は合成（観測記録ではない）

`gen_wave.py` は乱数から作る: 初期微動（3 秒から、2〜12 Hz、上下動が大きめ）・主要動
（9 秒から、地盤のフィルタ = 金井・田治見、卓越 2.5 Hz）・後続のゆっくりした波。最後に
気象庁の方法で計測震度を計算して、指定の値（既定 6.2 = 震度 6 強）になるよう全体を
定数倍する。`--intensity 5.2` で震度 5 強。
