# Chrono の拘束・物性（`PhysicsWorld::JointSpec` / `BodyOptions`）

Chrono が持っていて WizEngine が使っていなかった機能のうち、既存の
`PhysicsWorld` の口を広げるだけで入るもの（「A」の一群）。文書の定義は
`SceneDocument.h` 冒頭、値の型は `EditorTypes.h`、Chrono への変換は
`SceneInternal.h`（`toJointSpec` / `toBodyOptions`）に 1 か所ずつ。見本は
`assets/scenes/mechanisms.xml`。**遊星歯車の見本は `assets/scenes/planetary_gear.xml`**
（AT のトランスミッションを組む 1 段ぶん。歯数は CAD 図どおり太陽歯車 A 16・遊星歯車
B 22 × 4・内歯車 C 60・遊星キャリヤ D、モジュール 5 mm。太陽 ⇄ 遊星は外歯車、遊星 ⇄
内歯車は `epicyclic` の歯車拘束、遊星はキャリヤに hinge。太陽と内歯車は速度モータ
（制御器 `planetary` がパラメータ `sun_rpm` / `ring_rpm` から指令）、キャリヤが出力で、
ウィリスの式（キャリヤ = (Za × 太陽 + Zc × 内歯車) / (Za + Zc)）の値と並べてスコープに
出す。歯車の形は**インボリュート歯形の .glb**（`samples/planetary_gear/gears.py` が
作る `assets/models/planetary/*.glb`。寸法の唯一の定義もそこ）で見た目だけ = 当たり
判定は無く、回転の関係は拘束が決める。歯の位相は遊星の位置でかみ合うように合わせて
あり、拘束どおりに回る限りかみ合ったまま（断面で重なり 0・すき間 約 0.19 mm を確認）。
geom の無いボディなので慣性は `addFrame` の既定（m / 24）で、動力の流れ（トルク・
クラッチ・ブレーキ）の評価にはまだ向かない。**実機で動作を確認済み**（歯数を CAD 図に
合わせる前の 30 / 18 × 3 / 66 の版で）。

- **ジョイント 16 種**（`JointKind` / `JointType`）。基本 5 種に加えて
  Universal（`ChLinkUniversal`、axis = シャフト）、Cylindrical、Planar
  （axis = 面の法線）、PointLine（axis = 線）、PointPlane、Gear
  （`ChLinkLockGear`、`ratio` と 2 本目のシャフト `anchor2` / `axis2`。
  シャフト座標系はボディローカルへ手計算で直す `worldToBodyLocal`。
  **`epicyclic="true"` = body2 が内歯車**（`SetEpicyclic`。body1 の歯車がその内側で
  かみ合う = 遊星歯車のプラネット ⇄ リングギヤ。ratio は大きさだけが効き、
  回る向きはこれで決まる: 外歯車どうしは逆向き、内歯車は同じ向き。かみ合いの
  関係は 2 本のシャフトを結ぶ線から見た回転で立てるので、キャリアに載って公転する
  プラネットでもそのまま効く。Inspector のジョイント節の「内歯車」、JSON は
  `epicyclic`）、Screw
  （`ChLinkLockScrew`、`pitch` m/回転）、Spring（`ChLinkTSDA`、拘束ではなく
  力。地面側の取り付け点はアンカー、ボディ側は中心）。文書の type 名は
  `weld / hinge / ball / slide / distance / universal / cylindrical / planar /
  pointline / pointplane / gear / screw / spring / bushing / slideuniversal / spline`。歯車とねじはヘッダを
  `__has_include` で見て、無い版では「作らない」で済ませる（Distance と同じ）。
- **直動 + 自在継手（約束 v18、`type="slideuniversal"`）**: axis に沿った並進 1 つと axis に直交する
  2 つの回転が自由で、軸に直交する並進 2 つと axis まわりのねじれを止める。滑る線は body1 と一緒に
  回る（body2 の anchor の点が body1 の軸の線の上を滑る）。並進の位置は「body2 から見た body1 の変位」を
  その軸へ写した長さ（slide と同じ符号、0 = 張った位置）で、`range="lo hi"` は m。モータ・ばね・遊びは無い。
  Chrono は `WizLinkLockMasked(並進 X・Y、回転 Z)` を体の順を入れ替えて張る（ChLinkLock は 1 体目の
  マーカーを 2 体目の座標系で測るので、線を body1 に付けるため。範囲は符号を返して [-hi, -lo]）。
  ねじれは相対の四元数の成分で止めるので、十字軸の自在継手とは大きく傾いたときに違う（等速ジョイント寄り）。
  Multicore（手計算の範囲）では範囲を付けず警告する。
- **曲線に沿うジョイント（約束 v27、`type="spline"`）**: `points="x y z x y z ..."`（ワールド座標、2 点以上）を
  順に通る 3 次の補間曲線（区間ごとのエルミート、点 i の接線 = (1 - tension)(P[i+1] - P[i-1]) / 2、端は外に
  同じ点があるとみなす。`tension` は 0..1、既定 0 = Catmull-Rom）の上に body1 の anchor を保ち、axis を接線に
  揃える。body2 は `world` か固定のボディ（曲線はそこに付く）。自由なのは曲線に沿う並進と接線まわりの回転で、
  `twist="lock"` なら張ったときの横の向き（axis x 世界の +Y）をいつも +Y と直交に保つ（上り下りでも横へ転ばない）。
  モータは `motor="speed"`（target = 曲線に沿う速さ m/s、axis の向きで正、`maxforce` は N）だけ、`range="lo hi"` は
  曲線の端から外へ出られる長さ（m。lo は axis の逆向きの端、hi は axis の向きの端の先）。外部の物理プラグイン専用で、
  組み込みの物理は 1 度警告して張らない。制御器のセンサ `joint:<名前>.pos / vel` は axis への射影のままで、曲線に
  沿った長さではない。
- **掘れる地面（約束 v34、`<terrain deform="true">`）**: `<terrain deform="true" depth="2.5" soil="名前">` の高さ格子を、
  `Feature::DeformableTerrain` を宣言した外部の物理プラグインが持つ「掘れる地面」として張る（`World::setDeformableTerrain`。
  地面の当たりは物理が持ち、自前の接触は張らない）。子の `<digger body="名前" cut="x y z x y z" top="x y z x y z"
  dir="x y z" options="名前=値 ..."/>` でそのボディを掘る道具にする（点はボディの座標。cut = 刃先、top = 受ける面の上の縁、
  dir = 刃が入る向き、options = 物理固有の設定）。物理のパスの後（`Scene::endPhysicsPass`）に高さ（動く土を含めた値）を
  読み戻して描画の格子を差し替え、チャンクを送り直す（`SceneTerrainDeform.cpp`）。`/cam0/scene` の `terrainDeform` に
  地面の高さ（動く土を含めない値、行優先 `j * count + i`、地面のフレーム）・道具ごとの力（separation / deformation / contact、N）・
  かかえる土 `soilMass`・動く土 `looseMass` / `looseCount` が出る。作り直し（Reset）は張ったときの格子から張り直す。
  組み込みの物理は 1 度警告して今までどおり動かない地面にする。
- **1 次元のシャフト網（約束 v35、最上位の `<shafts>`）**: `<shaft name inertia w0>`（回転の 1 自由度。inertia 0 =
  物理の既定）・`<gear a b ratio>`（ω_b = ratio ω_a、負 = 逆回転）・`<jointlink shaft joint>`（軸をヒンジの相対回転に
  結ぶ。joint は `<equality>` の hinge の名前）・`<electricmotor shaft voltage resistance inductance torqueconstant
  emfconstant>`（L di/dt = V − R i − Ke ω、トルク Kt i）。`Feature::ShaftNetwork` を宣言したプラグインへ
  `World::setShaftNetwork` で渡す（`Scene::buildShafts`、buildJoints の最後 = ジョイントを張り直すたび）。
  `/cam0/scene` の `shafts` に軸ごとの `w` / `angle` とモータごとの `current` / `torque` が出る（`SceneShafts.cpp`）。
  AT の Chrono のシャフト網（`addShaftNetwork`）とは別の口（`setPluginShaftNetwork`）で、AT の作り直しに消されない。
  組み込みの物理は 1 度警告して無視する（ジョイントへの接続・電気モータは Core の網に無い）。
  **v36**: `<shaft damping>`（角速度の減衰 1/s、dω/dt = −damping ω。プラグインは軸と世界の間の粘性として
  歯車と一緒に陰に解いてよい）と `<engine shaft table torque throttle>`（トルク表のエンジン: 軸へのトルク =
  throttle × T(rpm)、`table="rpm トルク rpm トルク ..."` は rpm が増える順の折れ線で端の外は端の値、表が無ければ
  `torque` の一定。反トルクは固定のケースへ）。`ShaftEngineDesc` / `ShaftNetworkDesc::engines`。
  **v37**: `<engine targetrpm pgain dgain igain irange>`（回転数の制御器。targetrpm > 0 で有効、刻みの前に
  e = targetrpm − rpm から要るトルク pgain e + dgain (e − 前の刻みの e) + igain clamp(Σ e dt, ±irange) を出し、
  throttle = 要るトルク / T(rpm) を 0〜1 に制限する。throttle= は初めの値）。
  **v38**: `<planetary carrier sun ring k>`（単純遊星: ω_sun + k ω_ring − (1 + k) ω_carrier = 0、角速度の 1 行。
  k = 1 は差動 = carrier が入力、sun・ring が左右の出力で、入力の速度は出力の平均・出力のトルクは等しい。
  Core の AT の網の `ShaftNetworkSpec::Planetary` と同じ式）。`ShaftPlanetaryDesc` / `ShaftNetworkDesc::planetaries`。
  **v39**: `<clutch a b torque viscosity>`（クラッチ: ω_a − ω_b = 0 の角速度の 1 行、b を省くと固定のケース =
  ブレーキ。torque="時刻 上限 ..." で |τ| ≤ 上限（乾式: 上限より小さい間は付いて回り、超えると滑る）、
  viscosity="時刻 c ..." で τ = c (ω_a − ω_b) の柔らかい行（粘性、c = 0 は伝えない）。どちらも折れ線で端の外は
  端の値、省くと上限なし / 固い。時刻は網を張ってからの秒）。`ShaftClutchDesc` / `ShaftNetworkDesc::clutches`。
  **v40**: `<gear a b ratio ratios>`（変速機: ratios="時刻 比 ..." でその時刻から比を切り替える階段。最初の時刻より
  前は ratio、時刻は網を張ってからの秒。刻みの初めの時刻で引き、比が変わる刻みで角速度は拘束の撃力で新しい比へ
  飛ぶ）。`ShaftGearDesc::ratioTime / ratioValue / ratioCount`。Core の AT の網は読まない。
  **v47**: `<torqueconverter pump turbine geometry efficiency density diameter>`（トルクコンバータ: 流体で 2 本の軸を
  つなぐ。速度比 ν = ω_turbine / ω_pump、ポンプへの反トルク M_p = geometry(ν) density diameter^5 ω_pump |ω_pump|、
  タービンへ M_t = efficiency(ν) M_p（efficiency はトルクの倍率で、ν が小さいほど大きく 1 で 0 になるのがふつう）。
  geometry= / efficiency= は「速度比 値 ...」の折れ線（2 組以上、速度比は増える順、端の外は端の 2 点の直線）、
  density の既定 890 kg/m^3、diameter は必須。刻みの前の角速度で計算して陽に掛ける。ロックアップは無い）。
  `ShaftTorqueConverterDesc` / `ShaftNetworkDesc::torqueConverters`。Core の AT の網の Converter とは別。
  **v48**: 油圧の網。`<shafts tankpressure>` の子に `<hydraulicnode name compliance pressure>`（圧力を 1 つ持つ接合点。
  compliance = 溜まる体積 / 圧力 m^3/Pa、既定 1e-10）・`<pipe name from to length diameter density viscosity flow>`
  （流量を持つ管。流体の慣性 ρL/A と層流の抵抗 R = 128 ρν L / (π d^4)、ν は動粘度、既定 密度 800・ν 1e-5、flow は初めの
  流量で from → to が正）・`<pump name shaft from to displacement>`（軸で回すポンプ: 流量 displacement ω、軸へ
  −displacement (P_to − P_from)）。from / to の `tank` はタンク（圧力 tankpressure で一定、既定 0、pump の from の既定）。
  式は節点 compliance dP/dt = Σ入 − Σ出、パイプ (ρL/A) dQ/dt = P_from − P_to − R Q。キャビテーションは扱わない（負圧も出る）。
  /scene の `shafts.hydraulics` に nodes（pressure）・pipes（flow）・pumps（flow・torque）。軸の無い油圧だけの網も張れる。
  `HydraulicNodeDesc` / `HydraulicPipeDesc` / `HydraulicPumpDesc`、`World::hydraulicState`。Core の網は読まない。
  **v49**: 油圧のシリンダ・流量を抑えるパイプ・リリーフ弁。`<cylinder name joint in out areain areaout>`（直動ジョイント
  joint の 2 つの部屋を節点 in / out に結ぶ。body1 が body2 に対して axis の正へ動く速さ v で節点 in から areain v が出て、
  節点 out へ areaout v が入る。ジョイントの向きの力 P_in areain − P_out areaout を body1 に +、body2 に −。モータの付いた
  ジョイントには付けられない）・`<pipe maxflow pumping>`（maxflow > 0 で |Q| <= maxflow、pumping="true" で必要なだけ
  圧力を足して Q = maxflow に保つ = 定流量の弁・流れの源）・`<reliefvalve name node to cracking fullopen area drains length
  density viscosity>`（節点 node から to（既定 tank）へ drains 本（既定 6）の逃がし道。k 本目は圧力差が
  cracking + k (fullopen − cracking) / (drains − 1) を超えている間だけ開く面積 area / drains・長さ length（既定 0.1）の
  層流のパイプで、Q >= 0）。/scene の `shafts.hydraulics` に cylinders（force・velocity）・reliefvalves（flow・open）。
  `HydraulicCylinderDesc` / `HydraulicReliefValveDesc`、`World::hydraulicDeviceState`。
  **v50**: スプール弁 `<spoolvalve name ports="a b c ..."><stage time links="a b, c d"/>...</spoolvalve>`（口 = 節点の名前、
  tank は不可）。段は time（シミュレーションの時刻 s、増える順）から次の段まで効き、links の「,」で区切った組ごとに
  口どうしがつながって 1 つの圧力を持つ（損失・慣性の無い合流。体積を保つので、つないだ刻みの圧力は柔らかさで重みを
  付けた平均）。組に入らない口・最初の段より前はすべて閉じる（その節点へ入るパイプは行き止まり）。切り替えは刻みの
  始めの時刻で決める。/scene には出さない（段は文書と時刻で決まる）。`HydraulicSpoolValveDesc`。
  **v51**: 燃焼エンジン `<combustionengine shaft displacement maxtorque maxtorquerpm idlerpm maxrpm friction airfuel
  heatvalue volumetric volumetriccurve idleangle maxangle revolutions throttle>`（平均値エンジンモデル: 吸気の圧力 p の
  微分方程式 dp/dt = R T_im / V_im (絞りを通る流量 − シリンダへ入る流量) と、軸へのトルク = 図示トルク − 摩擦
  （friction="cfr0 cfr1 cfr2" の平均有効圧 bar、既定 0.97 0.15 0.05）− ポンプ損失。絞りの開き = idleangle（既定 10 度）
  + throttle (maxangle（既定 90）− idleangle) で、スロットル 0 でも閉じ切らない = アイドルとエンジンブレーキが式から出る。
  throttle= は「時刻 値 ...」の折れ線（0〜1、空なら 0）。公開しない絞りの最大面積と熱効率は「スロットル 0・負荷なしで
  idlerpm に釣り合う」「全開・maxtorquerpm で maxtorque」の 2 条件で決める。体積効率は volumetric（既定 0.92）を頂点に
  maxtorquerpm で最大の 2 次式（曲がり volumetriccurve、既定 0.9）。rpm > maxrpm（> 0）で止まる。p の初めはアイドルの
  釣り合い、軸の初めの速さは `<shaft w0>`。式の全部は `ShaftCombustionEngineDesc` のコメント。/scene には軸の w だけ）。
  **v52**: 部品へ実行中に値を書く。`<gear>` `<clutch>` `<combustionengine>` に任意の `name` を付け、制御器から
  `shaft:<部品>.ratio`（歯車の比 ω_b = ratio ω_a）・`shaft:<部品>.torque`（クラッチの伝えるトルクの上限 N m。b の無い
  クラッチ = ブレーキ）・`shaft:<部品>.throttle`（燃焼エンジン、0〜1）を書く。書いた値は次の刻みから、書き直すか網を
  張り直すまで文書の時刻表（ratios / torque / throttle）に代わる（制御器は毎刻み渡す）。センサ `shaft:<軸>.w angle` は
  直前の刻みの軸の角速度・回転角。車速で変速・クラッチ・ブレーキを切り替える状態機械を式で書ける。
  `World::setShaftInput(ShaftInput, index, value)`（index は setShaftNetwork の配列の並び）。Core は網を張らないので効かない。
- **向きで違う円錐の摩擦（約束 v53）**: `<geom frictionmodel="cone" friction2>` は、1 本目の軸（`frictiondir`）に μ・
  2 本目に friction2 の楕円の円錐（`(f1/μ)^2 + (f2/friction2)^2 <= N^2`）。frictionmodel を書かない friction2 は今までどおり
  2 軸の箱（v29 の意味）。円錐で 2 本の係数を持たないプラグインは `supports(Feature::AnisotropicCone)` に false を返して箱へ
  倒し、Charon は 1 度警告する。組み込みの物理は向きで違う摩擦そのものを持たない（今までどおり警告して無視）。
- **点列を通る縄（約束 v33、`type="rope"`）**: `points="x y z x y z ..."`（ワールド座標、2 点以上）を順に通る 1 本の
  縄。`via="world body1 body1 world"` で点ごとの持ち主（`world` = 世界に固定、`body1` / `body2` = そのボディに付いて
  一緒に動く。足りない点は world）を書く。縄は区間の長さの和が `distance`（0 = 張ったときの和）を超えないように
  引くだけ（たるむ・押さない）。途中の点はアイ / 滑車で、縄は摩擦なしで滑る = 張力はどの区間でも同じ。
  縄の質量・太さ・当たりは無い。反力（`/cam0/scene` の joints・`joint:<名前>` の力）は張力 N。`compliance` の 1 つ目は
  縄の伸びの柔らかさ (m/N)。モータ・range は無い。外部の物理プラグイン専用（`JointKind::Rope`、`JointDesc` の
  `points` / `pointCount` / `pointOwners`）で、組み込みの物理は 1 度警告して張らない。ジョイントの線は点列を
  順に結ぶ（ボディの点はそのボディの中心で近似して描く）。
- **折れ線に沿う面の速度（約束 v28、`<geom surfpath surfspeed>`）**: `surfpath="x y z x y z ..."`（ボディの座標、
  2 点以上）を順につないだ折れ線を経路とし、接触点に一番近い線分（3 次元の距離、同じ距離なら番号の小さいほう）の
  向き x `surfspeed`（m/s、負 = 逆向き）をその点の面の速度にする（曲がる・折り返すコンベア、長円の履帯）。
  線分の間の向きはぼかさない。閉じた輪は最初の点を最後にもう一度書く。2 点以上ある間は `surfvel` の代わりに効く。
  角の外側（一番近いのが 2 本の線分の共有する点 v）では、接触点が v より経路の先（`(p - v)・(前の向き + 次の向き) > 0`）
  なら次の線分の向き、そうでなければ前の線分の向き（角を回り損ねた物が前の向きのまま外へ運ばれ続けない）。
  効き方（接平面の成分だけ・摩擦で運ぶ）は `surfvel` と同じ。外部の物理プラグインだけが効かせ、組み込みの物理は
  1 度警告して無視する。速さを実行中に変える制御器の口は無い（エディタで geom を直すと呼び直す）。
- **回転の面の速度（約束 v31、`<geom surfspin surfcenter surfradius>`）**: 面が `surfspin="wx wy wz"`（度毎秒、
  ボディの座標）で `surfcenter`（ボディの座標 m、既定 0）を通る軸まわりに回っているとして、接触点 p の面の速度を
  `surfspin x (p - surfcenter)`（rad/s に直して）にする（回る円盤・ターンテーブル・曲がりコンベアの扇形）。
  `surfradius`（m、> 0）があれば、軸からの距離がそれ以上の点は 0。`surfspin` が零でない間は `surfvel` の代わりに効き、
  `surfpath` があればそちらが先（読み込みで警告）。効き方は `surfvel` と同じ。外部の物理プラグインだけが効かせ、
  組み込みの物理は 1 度警告して無視する。ボディは回らない（回るのは面の速度だけ）。
- **距離ジョイントの端点と縄（約束 v16）**: `<joint type="distance" anchor=".." anchor2="..">` で
  端点を body1 の上の anchor・body2 の上の anchor2（ワールド座標、張る瞬間の姿勢で固定）にする
  （anchor2 が無ければ今までどおり中心どうし。body2="world" なら anchor2 はワールドの点）。
  `range="lo hi"` は「距離 - 保つ長さ」(m) の幅で、`range="-1000 0"` のように上限 0・下限が長さ以下
  なら縄（短くはなれるが長くはなれない）。組み込みの物理は `ChLinkDistance` の片側の mode
  （UNILATERAL_MAXDISTANCE、下限 0・上限 1e4 以上なら MINDISTANCE）で、他の幅は固いまま警告。
- **可動範囲 `range="lo hi"`**（hinge / cylindrical は度、slide は m、screw は軸方向の m = 約束 v54 で外部の物理プラグインだけ。
  `ChLinkLock::LimitRz()` / `LimitZ()`）。**モータ `motor="speed|position|
  force" target=".."`**（hinge / slide のみ。screw は speed だけ = 回転 deg/s と maxforce N·m、約束 v54 で外部の物理プラグインだけ。`ChLinkMotorRotationSpeed /
  Angle / Torque`、`ChLinkMotorLinearSpeed / Position / Force`。拘束ごと
  置き換わるので Chrono では range と併用できない = 文書には両方残し、物理の側
  （`Joints::add`）が警告して範囲を捨てる。外部の物理プラグインには両方渡す
  （`JointDesc::limited` とモータが同時に立つ。掛けられるプラグインは両方掛ける）。
  目標値は `ChFunctionConst` で持ち、`setJointMotorTarget` が実行中に
  書き換える = イベントの `setMotor`）。**ばね `stiffness damping`**
  （spring 種類は 2 点間、hinge は `ChLinkRSDA` を拘束に添える、slide は
  中心間の TSDA）。**破断 `breakforce`**（`step()` の末尾 `Joints::checkBreaks`
  が `GetReaction2()` の力の大きさを見て `RemoveLink`。外れた番号は
  `takeBrokenJoints()` → Scene が文書の番号に直して `onJointBreak`
  トリガーへ。線も消える）。`breakmode="lateral"`（JSON の breakLateral、約束 v12）は
  反力から軸（axis を body2 と一緒に回した向き）の成分を除いた大きさで比べる（ヒンジが軸の
  向きに重さを支えたまま、横へ引きはがす力で切れる）。Chrono で分けられるのは拘束リンクの
  反力だけ（`linkReactionWorld` = GetFrame2Abs で回した GetReaction2）で、手計算・柔らかい
  Fixed・ばね・ブッシュは全体の大きさのまま（1 度警告）。
- **拘束の柔らかさ**（`<joint compliance="並進 回転" compliancedamping="時定数">`。m/N・rad/(N·m)・s、
  1 つだけなら両方に同じ値、書かない = 既定。柔らかさの上限 1、時定数の上限 1000 s）。止めている向きを力に
  比例して譲らせる。外部の物理プラグインへそのまま渡す。Chrono（core）では **Fixed だけ**効く: 柔らかい向きを
  拘束から外し（並進だけ柔らかい = ChLinkLockAlign、回転だけ = ChLinkLockSpherical、両方 = ChLinkLockFree）、
  リンクの ForceX.. / ForceRx..（ばね定数 1/柔らかさ、減衰係数 = ばね定数 x 時定数の線形ダンパ）で引き戻す。
  力は陽に入る（BB ソルバのまま使える代わりに、周期が刻みの数倍より短い固さでは振動が育つ）。反力はばねの力も
  含み、破断も効く。他の種類と Multicore は固いまま（1 度だけ LOGW）。柔らかさ 0 = 固い。
  **軸の向きだけ別の柔らかさ**（`axiscompliance="並進 回転"`、約束 v13 の `linComplianceAxial / rotComplianceAxial`）:
  axis に沿った並進と axis まわりの回転に compliance= の代わりに掛ける（負・書かない = compliance= と同じ、
  1 つだけなら並進だけ）。軸に垂直な 2 向きは compliance= のまま。例: ヒンジの軸方向だけ固く横へは柔らかい
  （`compliance="1e-3 1e-3" axiscompliance="0"`）、ロックの 1 自由度だけ柔らかい（`compliance="1e-10" axiscompliance="-1 2e-7"`）。
  減衰の時定数は柔らかさを書いた向きへ。Chrono の Fixed では 6 つの向きを個別に外せるリンク（Joints.cpp の
  WizLinkLockMasked、Z = axis）にして、柔らかい向き（正の値）だけをばねで引き戻す。
- **モータの力の上限**（`<joint motor="speed|position" target=".." maxforce="..">`。回転は N·m、直動は N、
  0 = 力を出さない = 自由に動く、書かない = 上限なし）。目標に届くのに要る力が上限を超えると、モータは上限の
  力で押すだけになる。外部の物理プラグインへそのまま渡す。Chrono のモータは拘束型で上限を持たず無制限のまま
  （1 度だけ LOGW）。
- **モータの柔らかさ**（`<joint motor="speed|position" motorcompliance="..">`、約束 v32 の motorCompliance）。
  モータが出す力 1 あたりに目標から外れてよい量（speed は m/s / N・rad/s / N·m、position は m / N・rad / N·m）。
  書かない = エンジンの既定、0 = エンジンが許すかぎり固く。力の上限ちょうどで重さを支えるブレーキで、既定の
  柔らかさによる這い（速さ = 柔らかさ x 力）を消すのに使う。外部の物理プラグインへ渡す。Chrono は 1 度 LOGW して無視。
- **ジョイントの解き方の希望**（`<joint solve="direct|iterative|both">`、約束 v41 の `JointDesc::solve`、
  並びは `FrictionSolve` と同じ。書かない = エンジン任せ、both = 直接法で解いた上で反復法の接触・摩擦の解きにも
  加える）。長い鎖（柔らかい weld の木・梁）を接触で支えるとき、接触の摩擦を反復法で解くエンジンでは、鎖を
  直接法だけで解くと摩擦が鎖を支えきれず根元が滑ることがある。外部の物理プラグインへ渡すだけで、組み込みの
  物理は使わない（JSON は `solve` = 0〜3）。
- **戻したら今の姿勢でつなぐ**（`<joint capture="true">`、約束 v44 の `JointDesc::captureOnEnable`、JSON は `capture`）:
  `enabled="false"` で始めたジョイントを制御器の `joint:<名前>.enabled` などで戻すとき、張ったときの 2 体の相対の
  姿勢へ引き戻さず、戻した時の相対の姿勢を保つようにつなぐ（つなぐ点は body1 側の張ったときの点のまま）。
  触れたらつかむ吸着のグリッパ（つかむ瞬間の相手の位置が前もって分からない）に使う。外部の物理プラグインへ
  渡すだけで、組み込みの物理には無い（1 度警告して、張ったときの姿勢で戻す）。
- **実行中にキネマティックに固める**（制御器のアクチュエータ `body:<名前>.kinematic`、約束 v56）: 0.5 をまたいで 1 にした
  刻みに速度 0 を書いてから `setBodyKinematic(true)` にし、その場に固める（力・接触では動かず、動く物を押し返す）。
  0 にすると力で動く物へ戻す（速度 0 から）。組み込みの物理（固定 + 速度）も外部の物理プラグインも同じ口。
- **接触の粘りの効く距離 `<geom cohesiondist>`**（約束 v56、m。`cohesion` の力と組で `World::setBodyCohesion` に
  渡す。任意の機能 `Feature::Cohesion`、持たないプラグインは 1 度警告）。組み込みの物理には距離の欄が無いので、
  力だけ使って 1 度警告する。
- **三角メッシュの大きさを実行中に変える**（制御器のアクチュエータ `body:<名前>.meshscale`、約束 v45 の
  `World::scaleTriangleMesh`）: `<geom type="mesh" collision="trimesh">` の物の当たりの形を、作ったときの頂点の
  その倍率（ボディの原点まわり、0 以下は無視）に置き換える。密度を保つ（質量は倍率の 3 乗、重心のずれは倍率倍、
  慣性は形から決め直す）。速度は変えず、大きくなって床にめり込んだぶんは接触が押し返す。見た目も同じ倍率で描く
  （`GameObject::meshScale`）。同じ値は渡し直さない。外部の物理プラグインへ渡すだけで、組み込みの物理には無い
  （1 度警告して形を変えない）。膨らんだり縮んだりする物（呼吸する袋・形の変わる道具）に使う。
- **触れたら外す**（`<joint release="<名前>:<名前>">`、約束 v42 の `World::addContactRelease` / `clearContactReleases`、
  JSON は `release`）: 2 つの組（オブジェクトの name、その名前の物が無ければ名前がその文字で始まる物の全部。制御器の
  touching と同じ決め方）の接触が初めて見つかった刻みに、その刻みの解く前にジョイントを外す（`setJointEnabled(false)` と
  同じ状態、1 回だけ）。同じ文字のジョイントは 1 つの決まりにまとめる（`Scene::buildContactReleases`、`buildJoints` の
  たびに張り直す）。制御器の `contact:..touching` → `joint:..enabled` は 1 刻み遅れる（触れた刻みは外す前の拘束で解く）ので、
  止めておいた物を触れたら動かす場面に使う。組み込みの物理は Chrono の接触を足すときのコールバック
  （`ChContactContainer::AddContactCallback`、衝突判定の後・Setup の前）で外す。Multicore は step の後に接触の組を見て
  外す（1 刻み遅れる、1 度警告）。外した刻みの時刻を `contact release: ... at t` のログに出す。
  **触れたら動かす**（約束 v43、`<body kinematic="true" release="<名前>:<名前>">`、JSON は body の `release`）:
  同じ文字の release を持つキネマティックのボディも同じ決まりに入り、その刻みの解く前に動く物へ戻す
  （`setBodyKinematic(false)` と同じ、速度は引き継ぐ）。当てられるまで動かない物（留めた木など）を世界への
  ジョイントで留めると相手を押し退ける固さが変わるので、キネマティックで留めて触れたら戻す。開始・Reset で
  キネマティックに戻る（`restoreAuthoredPoses`）。ジョイントだけ・ボディだけの決まりでもよい。
- **自在継手のモータ**（`<joint type="universal" motor="speed|position" target="1 本目 2 本目">`。deg/s・deg、
  1 つだけなら 2 本とも同じ、force は無い）。十字軸はジョイントのフレーム（Z を axis へ最短の回転で向けたもの、
  張ったときの姿勢）の X（1 本目、body1 に付く）と Y（2 本目、body2 に付く）で、符号はヒンジと同じ
  「body2 から見た body1」。maxforce= は 2 本に同じ上限。外部の物理プラグインへ渡す（約束 v15 の motorTarget2）。
  Chrono の ChLinkUniversal にはモータが無く、自由な自在継手のまま（1 度だけ LOGW）。
- **拘束の遊び**（`<joint slack="並進 回転">`。m・度、1 つだけなら並進だけ、書かない = 遊びなし）。weld / hinge /
  slide / cylindrical が止めている向きを、張った姿勢から ±この量までは自由に動かし、超えたところで止める。
  外部の物理プラグインへ渡す（回転は rad に直して）。Chrono（core）は遊びのある向きを拘束から外し、ChLinkLock の
  片側拘束の可動範囲（LimitX.. / LimitRx.. = [-遊び, +遊び]）で止める（`Joints.cpp` の slackDone）。並進は body1 に
  付いたリンク座標系で測る（Chrono へは body1 を 2 体目として渡す = body1 が傾くと遊びの向きも傾き、直動・円筒の
  自由な軸も body1 に付く。外部の物理プラグインの測り方に合わせた）、回転は相対の
  四元数の成分と sin(遊び/2) を比べる（小さい角向け。ヒンジが大きく回ると傾きの遊びがずれる）。モータ・可動範囲・
  柔らかさ・ばねと一緒のとき、Multicore、他の種類は遊びなし（1 度だけ LOGW）。
- **球ジョイントのコーン制限とねじれの範囲**（`<joint type="ball" cone="半角 1 半角 2" range="lo hi">`。度、cone が 1 つなら
  円のコーン）。フレーム（Z を axis へ最短で回したもの、張ったときの姿勢で両体に付く）で、body1 の Z が body2 の Z を
  中心の楕円のコーンに収まる。半角 1 = フレームの X へ倒れる向き、半角 2 = Y へ倒れる向き（0 < 角 < 90）。ball の
  range は body1 の Z まわりのねじれ（「body2 から見た body1」が右ねじで正）。外部の物理プラグインへ rad で渡す
  （約束 v19 の coneAngle1 / coneAngle2 と、Spherical の limited / limitLo / limitHi）。Chrono（core）は
  ChLinkLockSpherical の LimitRy（半角 1）・LimitRx（半角 2）・LimitRz（ねじれ）= 四元数の成分と sin(角/2) を比べる
  箱の形の近似（斜めへはコーンより多く倒れる）。Multicore は掛けない（LOGW）。
- **ジョイントの摩擦**（`<joint friction="係数" conefriction="係数">`、hinge / slide / cylindrical / ball）。
  拘束していない自由度に、動きと逆向きのクーロンの摩擦を掛ける: 上限 = 係数 x |ジョイントが位置を保つ反力|
  （回転の自由度はトルクの上限なので、係数は軸の半径を含む長さ m として読む。ball は回転の 3 自由度それぞれ）。
  conefriction は ball のコーンの縁に当たっている間だけ、縁に沿う動きと axis まわりの回転に効く。外部の物理
  プラグインへそのまま渡す（約束 v20 の friction / coneFriction）。Chrono（core）には無く、1 度 LOGW して無視。
- **反力の計測**（`jointReaction`。ばねはばね力）。Scene が毎ステップ
  `jointStats_`（poseMutex_ の下）へ写し、`/scene` の joints[] に `force /
  torque / broken`、UI の一覧に出る。モータの出力トルクもこれ。
- **材質・簡易応力**: 部品を選択し、質量の下で材質・荷重の仮定・断面を入力して
  「材質・断面を適用」。未設定を適用すると解除。プリセットの降伏強さ・耐力は参考値で、
  板厚・熱処理などに応じて実材の値に直す。質量・接触・外観は変化しない。
  `<body grade="SS400" stressLoad="axialBending" yieldMPa="245" areaMM2="100" modulusMM3="200">`
  に保存。`edit.set` の `strength` は `grade, load, yieldMPa, areaMM2, modulusMM3` の一括指定
  （解除は null）。XML の不正値は警告して無効にする。
  - シミュレート中、`/scene` の `joints[].strengthA/B` は端ごとの `equivalentMPa` と
    `safetyFactor`（降伏強さ÷相当応力。ゼロ応力では省略）。切断・未計測は結果なし。
    接続ごとの瞬時値で、同じ部品の全接続に同一断面を仮定する。
  - `axial` は a = |F| / A、`bending` は b = 1000 |M| / Z、`torsion` は
    √3 t（t = 1000 |M| / Zp、円形断面）。`axialBending` は a + b、
    `axialTorsion` は √(a² + 3 t²)。単位は N、N·m、mm²、mm³、MPa。
    例：軸力 1000 N、トルク 2 N·m なら上の XML の設定で 20 MPa、安全率 12.25。
  - 反力・反トルクは大きさのみ。方向や腕の長さからの曲げ換算、他の荷重の合算、
    応力集中、座屈、疲労は扱わない。延性材の降伏に対する目安で、強度保証には使えない。
- **リアルタイム応力分布（3D FEM）**: 直方体の剛体を選択し、Inspector の質量の下で
  荷重・固定面・材質を指定して「応力分布を表示」。シミュレート中の通常映像に
  ミーゼス相当応力（MPa）を重ねる。対象は同時に1部品。選択を外しても継続し、
  解除・シーン変更・対象削除で終了。編集に戻ると色を消し、再開・Reset で再計算する。
  条件はセッション中のみ有効。XML、質量、接触、動力学は変えない。
  - 荷重は選んだジョイント1個の反力・反トルク（力指定モータは駆動分も含む）。
    `Joints::wrench` で対象側の作用点とベクトルを取り、部品のローカル座標に戻す。
    非対応のプラグイン・手計算・付加ばね・切断時などは表示を消す。自動固定面は
    取付点の正規化座標の絶対値が最大の軸で反対側を選ぶ。実際の支持条件を確認し、
    必要に応じて変更する。指定荷重モードでは固定面の反対面に一定の合力を分布させる。
  - `web/solid.js` → `edit.solid` → `EditorState::Op` → `SceneSolid.cpp` →
    `physics/SolidStress.cpp`。物理スレッドで Chrono の `ChElementHexaCorot_8` と
    `ChContinuumElastic` から要素剛性と D B を求め、固定面の自由度を除いた疎行列を
    Eigen の LDLT で分解して再利用。各軸 2〜64 分割、合計 768 要素まで。荷重は
    作用点を挟む断面に補間し、偏心を含むモーメントを等価な節点力に変換する。
    5 / 10 / 20 Hz（シミュレーション時間、物理ステップが上限）で準静的に解き、
    `/scene` の `solid.sample` に最大応力・最大節点変位・荷重などを公開する。
  - RENDER は未変形の表面に各要素中心の応力を描き、剛体と同じ補間姿勢で動かす。
    色は 0〜指定上限。「自動（最大値）」は上限に 0 を、「降伏強さ」は現在の耐力を
    入れるので「設定を適用」で反映する。自動時の赤はその時点の最大値を表す。
    降伏強さを指定すると最大応力から安全率を表示。自重・接触・慣性・他の接続は
    個別に加算しない。等方線形弾性・微小変形の仮定であり、表面ピーク・衝撃・
    固定端近傍の値は分割や更新頻度に依存する。
  - 検算例: `control_arm` の arm（1200 × 80 × 80 mm）を −X で固定、合力 (6400,0,0) N、
    E = 200 GPa、ν = 0、8 × 3 × 3 分割。ポアソン収縮をなくした一軸引張なので、
    全要素 1 MPa、最大変位 0.006 mm。合力をゼロにすると応力・変位もゼロ。
- **ボディごとの接触物性 `<geom friction restitution rolling cohesion>`**
  （`SurfaceDesc`、負 = シーン設定に従う = 書かない）。指定のあるボディだけ
  専用の `ChContactMaterialNSC` を持ち（`materialFor`）、シーン設定の変更は
  「シーン任せ」の欄に追従する（`setSurfaceMaterial` が再解決）。共有材質の
  ボディを実行中に専用へ変えるのは形状に焼き込まれていて無理なので、
  `setBodySurface` が false を返し Scene が `physDirty` で作り直す。
  **合成方式 `<option combine="min|average|max">`**（`CombineStrategy`。
  Chrono の `ChContactMaterialCompositionStrategy` の仮想関数を上書き。
  `override` は付けない - 版によって無い関数があるため）。
- **衝突レイヤ `<geom layer="0..7" nocollide="1 3">`**（Chrono の衝突
  ファミリ。剛体が 0〜7、**ソフトボディの粒子は 8〜15**（以前の 1〜14 から
  移した）。Bullet は片側が拒めば当たらないので片方に書けば足りる。変更は
  衝突モデルの作り直し = `physDirty`）。当たらない相手とは接触も生まれない
  ので衝突トリガーも鳴らない。
- **接触の力と法線**（`activeContacts()`。`ReportContactCallback` の
  react_forces と plane_coord の X 軸。`activeContactPairs()` はここから
  導出）。`onCollision` ノードの `minforce`（value）と `normal`（vec =
  対象から相手へ向く法線と 60° 以内。零 = 問わない）がこれで絞る。vec の
  既定 (0,5,0) は impulse 用なので、`clampNode` が衝突ノードでは零へ倒す。
- **重力 3 成分 `<option gravity="x y z">`**（`SimSettings::gravityX / Z`、
  `setGravity`）と**ボディ別の重力オフ `<geom gravity="false">`**
  （`SetUseGravity` / `SetNoGravity` を SFINAE。Multicore は自前の積分で
  効かない版がある）。
- **重力場 `<option gravityfield="uniform|point|linear" gravitycenter="x y z"
  gravitystrength>`**（`SimSettings::gravityField` ほか、`PhysicsWorld::setGravityField`）。
  point = 中心へ向かう大きさ strength（m/s^2、距離によらない）、linear = 加速度
  -strength x (重心 - 中心)。場があるあいだ一様な重力は掛けない。Chrono は
  `GravityOverride::cancel` が毎ステップ速度に (場 - 一様な重力) x dt を足す（系の一様な
  重力は残す = 作り直しで当て直されても崩れない）。エディタの画面には欄が無い（文書と JSON だけ）。
  **制御器から中心・強さを動かせる**: 信号 `gravity:cx cy cz strength`（センサも同じ名前）。
  書いている間だけ文書の値より勝ち、やめると文書の値へ戻る（空気と同じ。保存しない）。
  種類は文書のまま（一様な重力のシーンで書くと 1 度警告して無視）。`Scene::setGravityOverride` が
  前に物理へ渡した値と比べ、変わったステップだけ `PhysicsWorld::setGravityField` を呼ぶ
  （外部プラグインへも毎ステップ届く）。
- **積分器 `<option integrator="euler|projected|implicit|trapezoidal">`**
  （NSC で組める 4 つだけ。HHT / Newmark は滑らかな系向け）と**ソルバ
  `solver="bb|apgd|psor|jacobi|minres"`**。どちらも Core のみ（Multicore は
  `setIntegrator` / `setSolver` が false を返し、既定以外を頼まれたときだけ
  1 回警告）。ソルバを替えたあとに反復回数を入れ直す順序に注意。
- **初速 `<geom velocity="x y z" angvel="x y z">`**（m/s, deg/s。
  `restoreAuthoredPoses` が置き直しの直後に `setBodyVelocity`。Reset でも
  同じ）と**イベントの `setVelocity`**（vec、value = 1 で加算）。
- **円柱部品の当たり判定**（`ExtraShape::cylinder`、`ChCollisionShapeCylinder`。
  Chrono の円柱は Z 軸なので部品の X 軸へ回す。固定の持ち主では 1 部品だけ
  の `addFrame` にする - 単独の円柱ボディの口は無い）と**三角メッシュの
  当たり判定 `<geom type="mesh" collision="trimesh">`**（`ShapeKind::Trimesh`
  は当たり判定だけの値。`ChCollisionShapeTriangleMesh`、`MeshCollision` の
  `loadCollisionTriangles`。凹形状の器・トンネル用で**固定の物に向く**。
  無い版・読めない場合は凸包へ倒す）。車輪のレイ（VehicleComponent）は
  円柱部品には当たらない（箱 / 球のみ、従来どおり）。
- **ジョイントの番号参照**（`onJointBreak` / `setMotor` の target、
  `NodeTargetKind::Joint`）。ジョイントを消したら `pruneJointNodes` が
  そのノードを消し、後ろの番号を 1 つ前へずらす。保存では端点の消えた
  ジョイントが落ちるので `jointRemap` で付け替える。
- **ブラウザ側**: Inspector の「物性」節（摩擦・反発・転がり・粘着・レイヤ・
  当てないレイヤ・重力・初速）、ジョイント節の追加行（`renderJointForm` が
  種類に合う行だけ出す。一覧の行クリックでフォームへ読込、✎ で
  `edit.joint.set`）、World タブの重力 X/Z・積分器・ソルバ・合成。
  コマンドは edit.set の新キー（surface / layer / nocollide / gravity /
  velocity / angularVelocity）、edit.joint.add の追加キー、edit.joint.set。
- **Multicore バックエンドでの扱い**（ソフトボディや大量の剛体のシーンで自動的に選ばれる系。下の「バックエンドの自動切替」）。
  Chrono::Multicore は自前の積分で、リンクが `IntLoadResidual_F` で足す力
  （`ChLinkTSDA` / `ChLinkRSDA` / トルク・力モータ）を拾わず、速度モータ
  （`ChLinkMotor*Speed`）は専用の一覧に登録されて `RemoveLink` で外れない
  （停止 → 再開で解放済みのポインタを触る）。そのため Multicore では
  **ばねとトルク / 力モータを手計算の力積**（`JointRec::Manual`、
  `Joints::applyManual` を `DoStepDynamics` の前に。ソフトボディのばねと
  同じ流儀）にし、**速度モータは角度 / 位置モータ + ランプ関数**
  （`ChFunctionRamp`、傾き = 速度。目標変更は今の角度から引き直す）で
  作る。Core では Chrono のリンクをそのまま使う。**可動範囲も Multicore は
  手計算**: Chrono の `ChLinkLimit`（片側拘束）は Multicore で範囲に
  当たった瞬間に系全体が NaN になった（実機で確認: 初速付きの振り子が
  ±60° に達する step 7 で全ジョイントの反力が NaN）。そちらでは接触と
  同じ速度レベルの力積（範囲を超えて進む相対角速度 / 速度だけを打ち消し、
  めり込みは 1 ステップ 20% で押し戻す）にする。Core は `ChLinkLimit`。
- **破断は `RemoveLink` ではなく `SetDisabled`**（`Joints::checkBreaks`）。走行中に
  リンクを外して `Setup()` を呼ぶと Multicore のデータマネージャが崩れ、
  拘束の付いた物が全部 NaN になった（実機で確認: 1 ステップ目に距離拘束が
  325 N を返して破断 → 5 ステップ後に全 NaN）。無効化したリンクは停止時の
  `removeAllJoints` がまとめて外す。開始直後 10 ステップは反力が収束途中で
  跳ねるので破断を見ない（`kWarmupSteps`）。
- **ボディ別の重力オフは手計算**。Chrono 9.0 には `SetNoGravity` /
  `SetUseGravity` が無い（SFINAE が両方落ちた）ので、`step()` が重力ぶんの
  速度を毎ステップ打ち消す（両バックエンド共通）。
- **衝突ファミリは `AddBody` の前に付ける**（`prepareBody`）。登録後に
  `SetFamily` すると Bullet はモデルを Remove / Add し直し、Multicore の
  衝突系は Remove が未実装で例外を投げる（ソフトボディの粒子が先に
  この順序だった理由）。
- **物理スレッドは例外を捕まえる**（main.cpp の `guarded`）。Chrono の
  例外はそれまでプロセスごと落として原因が残らなかった。捕まえたら
  `LOGE` とステータスに理由を出してエディタへ戻し、**通算 3 回**で物理を
  止めて描画だけ続ける（回数は成功しても戻らず、止まった後は編集も読込も
  処理しない = 再起動が要る）。包んであるのは編集の適用（`applyPendingEdits`）・
  エディタの更新（`stepEditor`）・Reset・ステップ・パスの終わり（`endPhysicsPass`）。
  「シミュレート開始で落ちる」の切り分けはまずコンソールのこの行を見る。
  **型の違う値を持った編集操作は回数に数えない**: `applyPendingEdits` が Op を
  1 件ずつ受け、nlohmann の型違いの例外はその Op だけ捨てて LOGW とステータスに
  出す（以前は `edit.set {"mass":"x"}` を 3 通送るだけで物理が止まった）。
- **実機で確認済み（Windows / Multicore、`mechanisms.xml`）**: モータ付きの
  腕・可動範囲付きの振り子・ばね・歯車・破断・材質違い・レイヤ・初速・
  無重力が動く。上の Multicore 向けの手計算（ばね / トルクモータ /
  可動範囲）・`SetDisabled` 方式の破断・重力オフの手計算は、その確認の
  過程で NaN と例外の原因を潰して辿り着いた形。**Core バックエンドの
  Chrono リンク経路**（`ChLinkTSDA` / `ChLinkRSDA` / `ChLinkLimit` /
  `ChLinkMotor*Speed`）は実機で未検証（Core を既定にしてから見つかったのは
  スリープの計時の問題だけ - 上の PhysicsWorld の項）。文書層は `g++ -fsyntax-only` と
  往復テストで通している。
- **診断ログ**（`PhysicsWorld::step`）: シミュレート開始の 2 ステップ目と
  1 秒後に `diag step ...`（バックエンド・ボディ数・リンク数・接触数）、
  最初の 2 秒で NaN を検出したらジョイントごとの反力の有限性を `LOGE`。
  `joint #N: ...` は生成ごと。「拘束の付いた物が消える」はまずこれを見る。
