# 遊星歯車式 AT（Chrono の 1D シャフト。`physics/ShaftNetworks` + `components/AtDriveline` + `src/transmission/`）

エンジンのトルク・回転数から、トルクコンバータ・遊星歯車列・締結要素の油圧・変速制御を
通って出力軸（車軸）のトルク・回転数までを解く。**動力学はすべて Chrono**（Chrono::Vehicle の
パワートレインと同じ 1D シャフトの部品を、3D の剛体と同じ `ChSystem` に入れる）。見本は
JATCO **JR913E**（FR 9 速。VR30DDTT と組む日産 Z / Q50 系）で、`assets/scenes/at_jr913e.xml`
（エンジンのトルクマップ + AT + 車両）と `assets/scenes/v6_engine.xml` の負荷モード
「AT (JR913E)」（Chrono の V6 のクランクに直結）が使う。

```
シーン文書 <control><transmission>（AtDesc）
  ├ transmission/AtKinematics … 構造の解決・段の変速比・要素の分担（純粋）
  ├ transmission/AtControl    … TCU（変速の判断・掛け替え）と油圧（純粋）
  ├ transmission/AtSignals    … 計測値と trans:<名前>.<量> の名前（純粋）
  └ components/AtDriveline    … AtDesc → ShaftNetworkSpec を組み、毎ステップ容量と荷重を与え、
        │                       結果を読む（ControlComponent が持つ）
        └ physics/ShaftNetworks … Chrono: ChShaft / ChShaftsPlanetary / ChShaftsClutch /
                                  ChShaftsTorqueConverter / ChShaftsTorsionSpring / ChShaftsGear /
                                  ChShaftsMotorSpeed / ChShaftBodyRotation（PhysicsWorld の担当）
```

- **Chrono のシャフト網**（`physics/ShaftTypes.h` が値型、`ShaftNetworks` が実体、PhysicsWorld の
  `addShaftNetwork / removeAllShaftNetworks / setShaftLoads / setShaftClutchLimits /
  setShaftMotorSpeeds / readShaftNetwork`）は AT を知らない汎用の口。ケースは網ごとの固定軸
  （-1）。遊星は `ChShaftsPlanetary`（shaft1 = キャリヤ、r = −(1 + k), 1, k = Willis）、締結要素・
  ロックアップ・ブレーキ・パーキングは `ChShaftsClutch`（箱型の拘束 = 止まるか容量で滑るかを
  ソルバが決める。容量は毎ステップ `SetTorqueLimit`）、ダンパとドライブシャフトは
  `ChShaftsTorsionSpring`、終減速は `ChShaftsGear`、トルコンは `ChShaftsTorqueConverter`
  （ステータ = ケース）。Core 専用（Multicore は ChShaft を積分しない）なので、
  `Scene::requiredBackend` が AT のあるシーンを Core にする。系を作り直すと網は消え、
  `PhysicsWorld::systemSerial()` が進む = ControlComponent が作り直す。
- **シャフトの並び**（`AtDriveline.h` の冒頭が正）: エンジン軸（torque は クランク + カバー +
  羽根車、speed / body はカバー + 羽根車だけ）・ロックアップ / ダンパの 1 次側・歯車列の軸
  （タービンは入力軸に、出力側の慣性は出力軸に足す）・終減速の後の軸・車輪 + 車両
  （m r² + 車輪の慣性）。
- **1 ステップの順番**（ControlComponent、PHYSICS スレッド）: ①read（直前の積分の角速度と
  各部のトルク → `trans:<名前>.<量>`）②制御器を評価して出力を当てる（`trans:` の入力は次に
  書くまで保持）③apply（TCU = AtControl が各クラッチの容量を決め、軸に荷重 = エンジンの
  トルク・油圧ポンプ・軸受と開いた要素の引きずり・かみ合いと終減速の損失・車両の抵抗を
  与える）④Chrono が積分。損失は前のステップのトルクから見積もる陽的な荷重。締結要素は
  滑っている間は動摩擦（`<element dynamic>`、すべり速度で 1 へ戻る）。
- **トルコンの表**（`<converter sr k tr>`、K は rpm/√(N·m)、0 = 容量ゼロ）: Chrono は容量係数
  K（(rad/s)/√(N·m)）を直線補間するので、AtDriveline が「容量 1/K² を直線でつなぐ」細かい
  折れ線（201 点）に引き直して渡す。K を直線でつなぐと 0（SR = 1）の手前でトルクが崖になり、
  Chrono が陽的に与える流体のトルクが振動する。逆駆動（エンジンブレーキ）は Chrono の約束で
  SR を 1 で折り返して同じ表を引き、トルク比 1（自前モデルの頃の `reverse` は廃止）。
- **物理のレートは 200 Hz 以上、ソルバは bb か psor**（Chrono のトルコンとねじりばねは各ステップ
  の初めに陽的に力を与えるので、ダンパの固有振動 ≈ 220 rad/s に対して刻みが粗いと発散する。
  本物の Chrono 9.0.0 で 120 Hz は発散・200 Hz は安定、APGD は 240 Hz でも発散 = シャフトの
  クラッチを解けない）。外れると網を作るときに LOGW。at_jr913e は 240 Hz、V6 は 3840 Hz。
  反復回数は 30 でも 100 と同じ結果。
- **入力の 3 通り**: `input="torque"`（エンジン軸に正味のトルクを荷重で与える。アイドル制御・
  燃料カット・TCU のトルク絞り `torque_request` もここ）・`input="speed"`（エンジン軸を速度
  モータで回す。AT が取ったトルクは `engine_torque` / `load_torque`）・**`input="body"`**
  （`<engine body="crank" axis="0 0 1">`。エンジン軸をシーンの剛体へ `ChShaftBodyRotation` で
  **直結**。トルクは Chrono の中でそのまま行き来する = 受け渡しの遅れが無い。axis はワールドの
  向きで、網を作るときの剛体の姿勢でローカルへ直す）。body では剛体へ直結した短い軸と
  エンジン軸の間に**切り離しのクラッチ**（入力 `couple`、1 = つなぐ・0 = 切る = フレックス
  プレートを外した状態）がある。V6 は AT を使わないモードで切り離す（ダイナモの測定に
  トルコンとポンプを掛けない）。body の TCU のトルク絞りは外のエンジンが受け取らない限り
  効かない（V6 の燃焼の式は読んでいない）。出力は `load="axle"`（下の項）か `load="vehicle"`（終減速・ドライブ
  シャフトのねじり・車輪 + 車両の転がり / 空気 / 勾配 / ブレーキ）か `load="dyno"`（出力軸を
  速度モータで回す台上試験）。
- **歯車列はデータ**（`<shaft>` `<gearset sun carrier ring zs zr>` `<element type a b>`
  `<gear name elements>` `<neutral>`）。段の変速比・要素の分担（入力 1 N·m あたり）は
  AtKinematics が解き、容量 0 の要素は「分担の最大 × rating × 1.4」。**JR913E の形と歯数は
  公表のギア比からの逆算**（JATCO の図面は無い）: 9G-TRONIC 系の 4 遊星 + 6 要素（ブレーキ
  A B C・クラッチ D E F、1 段 3 要素・隣の段と 1 要素の掛け替え）の全構成を総当たりし、
  9G-TRONIC の歯数（46/98・44/100・36/84・34/86）で 9G の公表比 10 個を 4 桁で再現する形が
  P4 のつなぎ方違いの 3 つだけ = 同じ運動学、と分かったので、その形で JR913E の比を小数
  3 桁で再現する整数の歯数（P1 60/128・P2 41/91・P3 38/86・P4 39/97、遊星は等配できる数）を
  選んだ。締結表は 1 ABD・2 BDE・3 ABE・4 BEF・5 AEF・6 DEF・7 ADF・8 CDF・9 ACF・R ABC。
- **変速（TCU = AtControl。冒頭の注記が正）**: 変速線はタービン回転（その段のとき）で、開度の
  1.5 乗で上げ線 1500〜6500 rpm / 下げ線 1050〜3500 rpm の間を動く。下げは下げ線より上に
  収まるいちばん高い段へ飛び越す（1 要素の掛け替えで行ける段だけ）、キックダウン、ブレーキ中は
  上げない、M レンジは 1 段ずつ。掛け替えは「パワーオンの上げ / コーストの下げ」= 準備 →
  トルク相 → イナーシャ相（締結側の容量を PI でタービン回転の軌道に合わせる。上げはエンジン
  トルクを 40% 絞る）→ 同期、「パワーオンの下げ / コーストの上げ」= 解放側を滑らせて先に
  回転を合わせてから掛け替え。**パワーオン / オフはエンジンが出しているトルクで決める**
  （body では切り離しのクラッチのトルク。Chrono の `GetTorqueReactionOnShaft` は剛体の側への
  向きなので、そのまま使うと符号が逆で、全開の上げをコースト扱いにして同期しなかった）。
  油圧は充填（fill 秒は力が出ない）+ 一次遅れ。ロックアップは 2 速以上・18 km/h 以上、
  アイドル + 250 rpm を割ったら素早く開ける。
- **文書は `<control>` の `<transmission>`**（`AtXml.h` の冒頭に全体）。**`preset="名前"` は資産
  `assets/transmissions/<名前>.xml`**（同じ書式の `<transmission>` がルートのファイル。同梱 =
  JATCO JR913E の `jr913e.xml`）の値から始めて、書いた節・属性だけを上書きする。ファイル自身も
  preset を書ける（4 段まで・輪は断る）、読めない / 不正な名前は警告して既定値から。読み手は
  `setAtPresetResolver` で差し替えられる（テスト用、既定 = `atPresetPath` を読む）。**特定の AT の
  値は C++ に持たない**（以前の `jr913eDesc()` は資産に出した。資産経由で読んだ値は以前の関数と
  書き出しが一致、at_jr913e の 8 秒のバッチ実行の CSV もバイト単位で一致）。同梱のシーンは中身を
  全部書いているので preset を使っていない。保存は常に全部を書く。読み込みは `clampAt` で
  丸め、AtKinematics で構造を解いてつなぎ先の打ち間違い・段の拘束の過不足・等配できない
  歯数を warnings に出す。本体は `EditorState::transmissions()`（`transmissionVersion()`）。
  数値の編集は 📄 XML。網を作るのは開始・Reset・定義の変更・系の作り直し・つないだ剛体の
  作り直し、エディタへ戻ると外す。/scene の `control.transmissions`（段・回転・車速・ロック
  アップ・作れなかった理由 `error`）と `formulas.transmissions`（ノードエディタの候補）。
- **信号**（`trans:<名前>.<量>`）: センサは engine_rpm turbine_rpm output_rpm wheel_rpm /
  engine_torque load_torque turbine_torque input_torque output_torque axle_torque / gear
  target_gear shifting phase ratio / tc_speed_ratio tc_torque_ratio tc_slip lockup lockup_slip /
  speed speed_kmh accel efficiency torque_request line_pressure power_in power_out と、要素ごと
  `torque_<要素>`（Chrono のクラッチの反トルク）`pressure_<要素>` `slip_<要素>`・軸ごと
  `rpm_<軸>` `w_<軸>`。入力は engine_torque engine_rpm throttle brake select（0 P 1 R 2 N 3 D
  4 M）manual output_rpm grade (rad) couple。
- **見本 `at_jr913e.xml`**: 制御器 `driver`（VR30DDTT 相当の全開トルク = 公表曲線、過給ぶんは
  0.35 s の遅れ、摩擦は回転数の 2 次式。program = 手動 / 全開加速 / 市街地 / ストール）と
  `anim`（3D の模式図: AT の軸ごとのボディを hinge の速度モータで回す。回転は 0.03 倍）。
- **確認（本物の Chrono 9.0.0 をこの環境でビルドし、PhysicsWorld + AtDriveline を同じ
  ソースのまま回して）**: 10 段の比が公表値どおり、ストール 2519 rpm・トルク比 1.90・車軸
  14.2 kN·m、全開で 0–100 km/h 4.74 s（ターボの遅れ無し）/ 4.98 s（at_jr913e の driver 式 =
  遅れ込み）、6 速直結の効率 93.5%（6000 rpm 全開）、キックダウン・急ブレーキの下げ・R、
  直結（クランクに見立てた剛体 + トルクモータ、燃焼トルクの脈動 ±200%）で 1→6 速、切り離しの
  間は駆動が抜ける。いずれも以前の自前の 1D モデル（陰解法 + 能動集合法。比較用に手元に
  残した）と変速の時刻まで一致。**エンジン本体（Scene・ブラウザ）での実行は未確認**。
- **走る車へ載せる口（2026-12-19）**: `<output case="chassis">` でケース（網のハウジング）を
  固定の軸ではなくその剛体の回転（エンジン軸 = `<engine axis>` の向き）に `ChShaftBodyRotation` で
  結ぶ（`ShaftNetworkSpec::housingBody`）= ブレーキ・ステータ・速度モータの反トルクが車体へ返り、
  車体が回ればケースも回る。**`load="axle"`** は 3D の車輪までつなぐ: 出力軸 → 傘歯車の終減速
  （`ShaftNetworkSpec::AngledGear` = `ChShaftsGearboxAngled`、ケースの剛体から見た相対回転で
  ω_diff = ω_out / finalDrive、向きを変える反トルクはケースの剛体へ）→ デフ（遊星 k = 1 = オープン、
  `lsdPreload` / `lsdLock` があれば左右のサイドギヤの間の摩擦クラッチ = 容量はイニシャル +
  ロック率 × 前のステップの車軸のトルク）→ 左右のドライブシャフト（ねじりばね、片側は stiffness /
  damping の半分。0 なら直結）→ `left` / `right` の車輪の剛体（`ChShaftBodyRotation`、軸は
  `axle` = ワールドの向きを開始時の姿勢でローカルへ。この向きに右ねじで回るのが前進）。車両の質量・
  抵抗・ブレーキはシーンの側（剛体・タイヤ・制御器）。センサに `wheel_l_rpm wheel_r_rpm
  axle_l_torque axle_r_torque lsd_torque`。つなぐ剛体は名前で引き（ControlComponent の
  `rebuildTransmissions`）、どれかが作り直されたら網も作り直す（`TransRuntime::linked`）。
  **Chrono 9.0.0〜10.0.0 の `ChShaftsGearboxAngled` は剛体の項の符号が逆**（拘束が t0 ω1 − ω2 + (t0 d1 − d2)·ω
  = 0 で、ケースごと剛体回転する動きを満たさず、剛体へ返す反トルクが軸と同じ向き = 角運動量が
  保たれない。同軸の `ChShaftsGearbox` は正しい）。`ShaftNetworks::add` が軸の向きを反転して渡して
  補正している（補正前は停止中にクリープのトルクで車体が余計にピッチ・ロールした）。Chrono の版を
  上げたら `ChShaftsGearboxAngled.cpp` の `LoadConstraintJacobians` を見直す。見本は
  `assets/scenes/rz34.xml`（下の「RZ34 相当の車」の章）。
- **未**: 一方向クラッチ（JR913E には無い）、遠心振り子ダンパ、油温による摩擦係数・粘性の
  変化、ライン圧の油圧回路（ソレノイド・バルブボディ）、変速の学習制御、要素の発熱、
  VehicleComponent（レイキャスト式）の車輪へつなぐ口、3D の歯車の形（いまは模式図）、
  Inspector での数値編集。
