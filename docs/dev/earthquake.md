# 地震体験シーン（見本 `assets/scenes/earthquake.xml`。`samples/earthquake/`）

マンションの 1 室を CSV の地震波形（加速度、気象庁の強震波形の書式）どおりに揺らし、家具が
滑る・倒れる・落ちるのを室内（部屋に載った XR カメラ cam0 = ダイニングの椅子に座った視点。カメラはこれ 1 つで、OpenXR モード
`CharonCore xr earthquake` で HMD が使う）から体験する見本。**エンジンへの
追加は `<part visible="false">`・`<control><table>`・`<source>` だけの `<formula>`・布
（`<cloth>`）・背景だけ別のパノラマ（`<environment sky>`）の 5 つ**（それぞれプレハブ・制御器・計算式・布・フォトリアル描画の章）で、残りはシーン文書。作り方・しくみの詳細は
`samples/earthquake/README.md`。

- **モデルは購入したアセットパックで、リポジトリに入れない**: 元データ `ConfidentialAssets/`、
  変換した `assets/confidential/`（.glb）、配置を含む `assets/scenes/earthquake.xml` は
  どれも `.gitignore` 済み（コミットも公開も外部サービスへの送信もしない）。入れてよいのは
  `samples/earthquake/` のスクリプトと、合成した波形 `assets/data/quake_sample.csv`
  （`gen_wave.py`。計測震度 6.2 の合成波で観測記録ではない）・音 `assets/audio/quake_rumble.wav`。
  シーンは `build_scene.py` が Unity のシーン（YAML）と FBX を自前で読んで作る。
- **部屋は重力を切った 100 t の剛体で、制御器 `quake`（`quake.txt`）が力で揺らす**:
  加速度を 2 次のハイパス（ウォッシュアウト 0.08 Hz）に通して速度・変位の目標を作り、
  `body:room.fx fy fz = M ×（加速度 + PD）`、向きは `tx ty tz` の PD で保つ。**ジョイントは
  使わない**: 世界 → 台 → 台 → 部屋を直動の速度モータ 3 本でつなぐ方式は、Core / NSC の
  反復ソルバ（bb、30〜80 回）が重い鎖を解ききれず、開始から約 1 秒で発散した（モータの
  目標が 0 でも起きる）。**`<body mass>` の上限は 1e9 kg**（`clampBody`。以前は 100000 kg で、
  それより重く書くと黙って丸められ、書いた慣性モーメントとの食い違いが出た）。**部屋は掴めない**（`<body name="room" grabbable="false">`。固定ではない
  ので、印が無いとクリック・タッチ・XR の手で壁や床を触ると部屋ごと引っぱった）。
- **家具の当たり判定は見えない collide 部品の箱**（部屋 525 個・動く物 99 体）。躯体は面の
  向きごとの板（格子の箱は角で両側へ膨らんで壁ぎわの家具にめり込む）。置いた姿勢の
  めり込みは `build_scene.py --report` で点検する。**家具の箱は体積の大きい順に上限まで、
  ただし足（底に接する箱）は別枠で残す**（`collision.py` の `_pick_feet`: 選んだ箱の接地面の
  凸包から外へ出る足を、遠い順に 6 個まで）。大きい順だけで切っていたときは、ベッドの脚が
  4 本のうち 1 本しか残らず、動いたとたんに枠の底（床から 15 cm）まで沈んで、見た目の脚が
  床に埋まった（椅子・机・棚も同じ。足した箱はモデルごとに計 16 個）。確認（実機）: 本震を通してベッドの
  傾き 0°・4 本の脚の底が床の高さのまま、椅子と机も沈まない。
- **物がぶつかったときのガシャン**: イベントアセット `crash`（onCollision minforce 30 N → playAudio
  target -1 = 触れた相手）を部屋と全部の動く物に付け、動く物ごとに 3D の音源 `crash_<物>`
  （`audio/quake_crash.wav` = `gen_wave.py` の合成音、重い物ほど低い pitch、音量 0.35、`group="crash"`・
  `playonawake="false"`）を置く（`build_scene.py` が書く）。部屋には音源が無い = 床・壁に当たれば落ちた
  物の位置で鳴る。地震 70 秒で発火は 50〜200 回（本震に集中、回ごとに違う）。**揺れている間だけ鳴らす**:
  `quake.txt` の `audiogroup:crash.volume = on * (t > 1.5)`（S で戻した瞬間・待機中・揺れ始めの 1.5 秒は
  音量 0）。地鳴りは 350 gal で音量 1.5。確認: 窓モードで音を WAV に録って本震の間に鳴り、Space と S の
  瞬間に鳴らない。
- **洗面所と風呂場は消してある**（椅子の席から見えない）: `build_scene.py` の `REMOVED_AREA`（中心が範囲に
  あるまとまりと、頂点が全部範囲にある躯体の三角形を落とす。動く物 99 → 85 体）と `CLOSE_DOORS`
  （洗面所の入口の開いた扉を閉める）。
- **操作はゲーム風（Space でスタート・S でリセットして待機）**: シミュレートを始めると揺れずに
  待ち（`param:start` の既定 0）、Space = 待機中だけ揺らし始める、S = `scene:reset` で部屋と家具を
  全部置いた場所へ戻して待機（同じ S で `xr:recenter` も立て、HMD の視点をその場で椅子へ合わせる =
  体験者を座らせてから S。上の「XR カメラ」の章の位置合わせ）。**波形を最後まで流したら、終わってから
  3 秒で S と同じく待機へ戻る**（`fin`。視点の位置合わせはしない = S だけ）。**波形の CSV は O キー（イベント `keys`）か
  制御盤で替えられる**（待機中に替えたら次の Space から新しい波形、揺れている間なら `swap` =
  `increased(table:quake.changes)` で待機へ戻る）。**窓の下に 3 つのボタン**「波形CSVロード」「スタート」
  「終了」（Canvas `controls` = overlay なので HMD には出ず、窓とブラウザだけ。何をするかは
  イベント `buttons`。揺れている間は 3 つとも `visible` で消し、待機で戻す）。確認（Windows
  実機・Window モードの窓へマウスを送って）: スタートで揺れてボタンが消える（その間は押しても効かない）・S の後にまた
  押せる・ロードでダイアログ・終了で正常に終わる。OpenXR のミラーの窓では未確認（同じ経路）。**待機中は画面を薄暗くして真ん中にロゴ**: Canvas `standby`（camera
  の板 = 頭の前 0.25 m・2.4 × 2 m で視野を覆う = HMD の目にも出る）の幕 `dim`（黒・不透明度 0.88。
  窓の外のような HDR の明るい所は薄い幕では暗くならないので濃い）と子の `logo`
  （`assets/textures/wizapply_logo.png` = Wizapply のロゴの .ai を Windows.Data.Pdf で描いた PNG）を、
  式が `ui:standby:dim.visible = 1 - on` で揺れている間だけ隠す。待機中は `scene:freeze = 1 - on` で
  動く物を全部その場で止める（止めないと棚の箱や瓶が接触の解き残しで細かく震え続けた）。**キーの割り当ては
  イベント `keys`**（onKey → setVar で変数 `start` / `stop` を 1 ステップだけ 1 にする。O は onKey → appControl）、状態の式は
  `quake.txt` の先頭（`go = var:start` など。`events.md`）。S を appControl の `reset` へ直結しないのは、Reset では `param:start` が
  残り、揺れ始めてしまうため。確認（Windows 実機・Window モード）: 待機の絵・Space で
  幕が消えて揺れる・S で `quake.playing` 0・再生時刻 0・幕とロゴが戻る、押しっぱなしで 2 回
  Reset しない、待機中の動く物の速さが全部 0（止めないと最大 0.14 m/s）・Space で全部が動き出す。ブラウザ・HMD は未確認。
- **CSV の値は共有メモリへも出る**（`quake.txt` の末尾、config.json の `sharedMemory.enabled` のとき）:
  再生時刻で補間した CSV の値そのまま（gal）をチャンネル `quake.NS` / `quake.EW` / `quake.UD` と
  `quake.time`（列を読んだ再生時刻）/ `quake.duration` / `quake.playing` へ毎ステップ書く（下の
  「共有メモリ」の章。時刻と値を組で読むならスナップショット）。確認（Windows 実機）: 外の Python が
  スナップショットで読んだ組が CSV の補間値と誤差 0 で一致、実時間 1.00 倍のまま。
  **WIZMO（SIMVR）で揺らす** `samples/earthquake/quake_wizmo.py`（配布物は `package.py --simvr` で
  `simvr/` に同梱し、`start.bat` がエンジンより先に別の窓で起動する。`--exit-with-engine` = エンジンが
  終わったら中立へ戻して終わる。客先に Python 3 が要る）: その組を cam0 の視点（ヨー −170°）の左右・前後・
  上下に直し、ロール / ピッチ（±1.0 = ±10° = ±0.5 G）とヒーブ（±1.0 = ±0.3 G）で送る（100 Hz・
  ローパス・乗降位置からのソフトスタート。速度ゲイン Normal・速度 0.5・加速度 0.1。シミュレート
  していない（エディタ）・エンジンが居ないときは乗降位置。WIZMO のモジュールは `wizmo_python/`）。
  確認: 装置なしの `--dry-run` でエンジンの起動 / 終了に追従、実機（SIMVR4DOF）で揺れに付いて動く・
  エディタへ戻すと乗降位置になる。
- **カーテンは布（`<cloth>`）**: パックのカーテン（窓の脇へ寄せて束ねた形が 8 枚、幅
  0.3〜0.4 m）は `room.glb` に焼かず、`build_scene.py` が外接箱から `<cloth body="room">` を
  書く（上の辺の中央・幅・高さ・材質の色、束の厚みをひだの深さに、後ろの面 = 窓の側と床の
  `<plane>`）。部屋の加速度が慣性力として揺らす（下の「布」の章）。元のメッシュとテクスチャは
  使わない。
- **絵作りは室内の写真に合わせる**: 光と映り込みは**室内の環境マップ**
  （`samples/earthquake/probe_env.py` が、パックに入っている作者の焼いたリビングの反射
  プローブ = 6 面の帯の EXR を、Filament 付属の mipgen で読んで正距円筒の
  `assets/confidential/jp_apartment/room_env.hdr` にする。コミットしない）、窓の外は**別の空**
  （`<environment sky>`。`sky_hdr.py` が手続きで作る `assets/env/haze_sky.hdr`）。プローブの
  ままだと天井が壁の半分以下の明るさの黄土色になる（天井を照らすのは環境マップの下半分 =
  木の床だけ）ので、平均の色を無彩色へ寄せ・下半分を 1.8 倍に明るく彩度を半分にしてある
  （下から光るライトで補う方法は家具を素通りするのでやめた）。太陽は Unity のシーンの平行光の
  向き（窓から差す仰角 約 18° の日）で 8000 lx、露出は f/4・1/60・ISO 400（EV 7.9）= 窓の外は
  白く飛ぶ。`<visual>` は作者の Post Processing Stack のプロファイルに寄せた（ACES・AO・
  ブルーム・SSR・ビネット・少し暖かい色）+ PCSS の影（4096）。Unity のシーンのライトは全部
  焼き込み（ライトマップ）で、ライトマップは使えない（UV2 と割り当てが `LightingData.asset` の
  中）。ライト・露出だけを直すときは `build_scene.py --no-glb`。
- **確認（Windows 実機・web モード）**: 警告 0 件で読める、開始直後から安定、70 秒の波形を
  通して実時間 1.00 倍（100 Hz × 反復 30 回、ソルバ 約 7 ms）、床の最大加速度 822 gal・
  変位 25.6 / 18.9 / 6.1 cm が波形から計算した値と一致、目標とのずれ 0.09 mm 以下・傾き
  0.004° 以下、揺れの最中の Reset と「地震を始める」の入れ直しで最初から、家具は 99 体中
  55 体が 5 cm 以上動き 9 体が落ちる。**未確認**: HMD（OpenXR モード）・Window モード・
  制御盤の窓の表示・音の聞こえ方。
