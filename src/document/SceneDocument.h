#pragma once

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Xml.h"
#include "document/EditorTypes.h"
#include "document/FluidTypes.h"
#include "document/AudioTypes.h"
#include "document/ClothTypes.h"
#include "nodebeam/NodeBeamTypes.h"
#include "transmission/AtTypes.h"
#include "ui/UiTypes.h"
#include "ui/UiValue.h"  // NodeFieldValues

// シーン文書（保存・読込・受け渡しの単位）と、その XML 表現。
//
// ---- なぜ XML か -----------------------------------------------------------
// シーンの「中身」は MuJoCo の MJCF に倣った XML を正とする。要素の入れ子で
// 世界の構造（worldbody の中に body、body の中に geom）がそのまま見え、値は
// 全部属性に入るので、手で書いても差分を見ても読める。SceneDocument はその
// XML と 1 対 1 に対応する値型で、Scene（実体）と XML（ファイル）の間に
// 立つ唯一の経路になる:
//
//   Scene（Chrono / Filament の実体） <-> SceneDocument <-> XML テキスト
//
// ---- 書式（MJCF に寄せた点・違う点）----------------------------------------
//   <wizengine model="名前" version="4">
//     <option gravity="x y z" integrator solver combine contact young poisson modal .../>
//                                       ... gravityfield="uniform|point|linear" で重力場:
//                                       point = gravitycenter="x y z" へ向かう大きさ
//                                       gravitystrength（m/s^2、距離によらず一定）、
//                                       linear = 加速度 -gravitystrength x (重心 - 中心)
//                                       （1/s^2）。point / linear のあいだ gravity は掛けない。
//                                       ... シミュレート設定（MuJoCo の option）。
//                                       空気抵抗も MuJoCo と同じ density（kg/m³、0 =
//                                       無し）/ wind="x y z"（m/s）+ airdrag（Cd の倍率）/
//                                       airlift（板の揚力の倍率）/ magnus（マグヌスの倍率）。
//                                       atmosphere="true" なら密度を気象条件 temperature
//                                       （℃）/ humidity（%）/ pressure（海面気圧 Pa）/
//                                       altitude（標高 m）から出す（fluid/Atmosphere.h）。
//                                           integrator = euler / projected /
//                                           implicit / trapezoidal / hht / newmark、
//                                           solver = bb / apgd / psor / jacobi /
//                                           minres / sparselu / sparseqr /
//                                           pardiso / mumps（直接法は smc 専用）、
//                                           combine = min / average / max、
//                                           contact = nsc / smc（ペナルティ法。
//                                           young / poisson は SMC 材質の既定）、
//                                           modal = 固有振動数を求める本数
//     <visual>                          ... 描画品質（MuJoCo の visual）。
//       <quality shadowMap cascades shadow contactShadows msaa taa fxaa/>
//       <postprocess enabled ssao ssaoIntensity bloom ssr dof dofBlur vignette/>
//       <exposure aperture shutter sensitivity/>   ... 物理カメラ（F 値・秒・ISO）
//       <grading tonemap contrast saturation temperature tint/>
//       <marks grid gridStep icons jointLines centers contacts colliders/>
//                                         ... 画面に重ねる目印（editor::ViewMarks。
//                                           既定と違う項目だけ書く。全部既定なら節ごと無し）
//     </visual>
//     <asset>
//       <mesh name="apple" file="apple2.glb" scale="1"/>
//       <mesh name="room" file="models/room.ply" scale="1"/>
//                                    ... 拡張子 .ply = ガウシアンスプラッティング（3DGS）
//       <event name="pickup"> <node .../> <wire from to/> </event>
//       <event name="follow_car" file="events/follow_car.xml"/>
//                                    ... 共通イベント（イベントライブラリ）。中身は
//                                        file（assets/ 相対）が持ち、ここは参照だけ。
//                                        子要素を書いても無視（警告）。下の
//                                        parseEventAssetXml / eventAssetToXmlText
//       <formula name="arm_pid"> <source line/> <node .../> <wire .../> </formula>
//                                    ... 計算式アセット（formula/FormulaXml.h）。
//                                        <control> の <controller formula> が参照する。
//                                        <source> は数式エディタで書いた元のテキスト
//       <prefab name="sedan"> <part name type pos euler size rgba socket collide/> </prefab>
//                                    ... <geom> を書かない <body mass> は「部品だけの
//                                        フレーム」（ShapeKind::None。階段など）
//                                    ... 見た目の部品の集合（EditorTypes.h の
//                                        PrefabDesc）。<body> の <prefab name/> で付ける。
//                                        collide="true" の部品（箱 / 球）は付け先の
//                                        当たり形状に足される（階段など）。
//                                        type="mesh" の anim="Idle" は glTF のクリップを
//                                        名前で選んで繰り返し流す（空・無し = 静止）
//       <nodebeam name="softcar" file="nodebeams/softcar.xml"/>
//                                    ... ノード＆ビーム構造（汎用のソフトボディの網。
//                                        nodebeam/NodeBeamXml.h）。file があれば
//                                        グローバル（中身は assets/ のファイル）、無ければ
//                                        <node> <beam> <wheel> <powertrain> <flexbody> を
//                                        ここに書く。<body> の <nodebeam name/> で付ける
//                                        visible="false" の部品は描かない（当たり
//                                        判定だけの箱。プレハブの編集中だけ見える）
//       <font name="jp" file="fonts/NotoSansJP-Regular.otf"/>
//                                    ... UI の字のフォント（<text font="jp">）
//       <ui name="hud" file="ui/hud.xml"/>
//                                    ... UI アセット（<canvas ui="hud">）。file が
//                                        あれば中身は共用ファイル（assets/ui/）、
//                                        無ければ中身を子要素に書く。書式は
//                                        ui/UiXml.h
//     </asset>
//     <worldbody>
//       <environment hdr="studio.hdr" intensity="30000"/>
//       <ground size="10" visual="8" texture="textures/ground.png" tile="2"/>
//                                    ... pos / euler は既定（原点・回転なし）でなければ書く
//       <terrain data="hills" guid="(32 桁の hex)" pos="0 0 0" euler="0 0 0"
//                rgba="..." roughness="0.9" metallic="0"/>
//                                    ... 起伏のある地面（
//                                        EditorTypes.h の TerrainDesc）。
//                                        高さ格子と size / resolution / height、
//                                        塗り分けの層（テクスチャ・タイル）は
//                                        assets/terrains/<data>.terrain が持つ
//                                        （XML には書かない。旧属性 texture /
//                                        tile は読込で層 0 へ移す）。pos の y は最低点
//       <light .../> <camera .../>
//       <camera name="cam2" type="xr" pos="0 0 3" yaw="180" body="car"
//               height locomotion="walk|fly" move="head|body" speed run
//               turn="snap|smooth" snap turnspeed step radius/>
//                                        ... XR カメラ（一人称のリグ = 足元と向き。
//                                        頭は HMD / マウス。xr/XrTypes.h が属性の一覧）
//       <body name pos euler fixed>       ... grabbable="false" = シミュレート中に掴めない
//         <geom type size mass rgba collision="trimesh"   ... mesh は "none" も可
//               parts="true"                           ... mesh: プリミティブごとの凸包を部品に
//               friction restitution rolling cohesion   ... ボディごとの接触物性
//               young poisson                          ... SMC のヤング率・ポアソン比
//               frictionmodel frictionsolve           ... 摩擦モデル（プラグインだけ）
//               frictionnormal frictiondir             ... 法線力の固定 (N)・箱の 1 本目の軸
//               friction2 slipvisc slipvisc2            ... 2 本目の軸の摩擦係数・軸ごとの滑りの柔らかさ
//               contactreduce="5"                      ... 接触点をまとめて間引く細かさ（プラグインだけ）
//               layer nocollide="1 3" gravity="false"  ... 衝突レイヤ・重力オフ
//               velocity="x y z" angvel="x y z"        ... 初速 (m/s, deg/s)
//               force="x y z" torque="x y z"/>         ... 定常荷重 (N, N·m。ChLoad)
//         <event name="blink"/>            ... このオブジェクトに付ける
//         <wheel name pos steer driven group brake handbrake>  ... 車輪 1 本（何本でも）
//         <antiroll wheels="a b"/> <steering/> <powertrain>    ... スタビ・舵・駆動系
//                                          （書式は vehicle/VehicleXml.h。以前の <vehicle> は
//                                              警告して部品へ読み替える）
//         <prefab name="sedan"/>           ... 付けるプレハブ（見た目の部品）
//         <nodebeam name="softcar" rgba="r g b a"/>
//                                          ... 付けるノード＆ビーム構造（geom の無い固定の
//                                              代理になる。rgba = flexbody の tint の色）。
//                                              旧書式の <softcar> は警告して
//                                              <nodebeam name="softcar"/> へ読み替える
//         <soft res="4" stiffness="4000" damping="0.3" shear="1" bend="0.5"
//               iterations="2"/>           ... ソフトボディ（粒子の格子 +
//                                              ばね。EditorTypes.h の SoftDesc）
//       </body>
//       <cable name="rope" body1="hook" anchor1="0 3 0" body2="none" anchor2="0 1 0"
//              segments="16" diameter="0.02" young="1e7" density="1000" damping="0.01"
//              collide="true" rgba="..."/>
//                                    ... FEA のケーブル（ANCF 梁要素）。端は
//                                        body（名前 / 番号）、world（固定点）、
//                                        none（自由端）。Core バックエンド専用
//                                        （Multicore は FEA を扱えない = 自動で
//                                        Core に切り替わる）
//       <emitter name="flame1" body="piston1" pos="0 0.05 0" radius="0.03"
//                height="0.01" rate="0" life="0.05" size="0.01" grow="3"
//                speed="0.3" inherit="1" rgba="1 0.85 0.5 1" rgba2="0.9 0.18 0.03 1"
//                intensity="4" light="0" lightrange="0.3" max="256"/>
//                                    ... パーティクルのエミッタ（見た目だけ。
//                                        EditorTypes.h の EmitterDesc）。量は
//                                        rate か、制御器の emitter:<名前>.rate
//       <cloth name="curtain1" body="room" pos="1.2 2.1 -4.9" size="1.1 2.0" segments="8 14"
//              pin="top|corners|none" density="0.3" stretch="1000" bend="0.0001" damping="0.01"
//              drag="1" pleats="6" pleatdepth="0.03" rate="50" margin="0.01" rgba="..." roughness="0.9">
//         <plane pos="0 0 -5" normal="0 0 1"/>
//       </cloth>                      ... 布（カーテン・旗。見た目だけ = 剛体とは力をやり取り
//                                        しない。Chrono の FEA のシェルで、付け先の座標系で解く。
//                                        pos = 上の辺の中央、<plane> = 越えない面。どちらも付け先の
//                                        ローカル。document/ClothTypes.h）
//       <audiosource name="engine" body="car" pos="0 0.5 -1" clip="audio/engine_loop.wav"
//                    volume="0.8" pitch="1" loop="true" playonawake="true" mute="false"
//                    spatialblend="1" pan="0" mindistance="1" maxdistance="60"
//                    rolloff="logarithmic|linear" doppler="1" group="crash"/>
//                                    ... 音源（Unity の AudioSource。鳴らすのはブラウザ。
//                                        spatialblend 0 = 2D・1 = 3D。group = 制御器の
//                                        audiogroup:<名前> がまとめて動かす。document/AudioTypes.h）
//       <audiolistener body="car" pos="0 1 0" euler="0 0 0" volume="1" doppler="1"
//                      soundspeed="343"/>
//       <audiolistener camera="cam1"/>
//                                    ... 耳（単一要素。無ければ各ページのカメラが耳。
//                                        body = その物、camera = そのカメラに固定）
//       <water pos="0 0 0" size="10 10" density="1000" drag="1" wave="0.1" period="4"/>
//                                    ... 水面（浮力・抗力。単一要素。document/FluidXml.h）
//       <fluid spacing="0.04" density="1000"> <block pos size velocity/> </fluid>
//                                    ... 流体粒子（Chrono::Multicore の流体コンテナ。
//                                        単一要素。文書にあれば Multicore を選ぶ）
//       <canvas name="hud" mode="overlay|camera|world" cameras="0 1" height="1080"
//               order distance pos euler size ui="hud">
//         <image id parent name anchor pivot pos size color file .../>
//         <text id parent name text font fontSize align outline outlineColor .../>
//         <anim name loop autoplay> <key element t alpha .../> </anim>
//       </canvas>                    ... UI の台紙と部品（ui/UiXml.h。属性は
//                                        性質の表 ui/UiProps と Canvas の属性の表）
//     </worldbody>
//     <equality>
//       <joint type body1 body2 anchor axis
//              range="lo hi"             ... 可動範囲（hinge は度、slide は m）
//              motor="speed|position|force" target=".."  ... 駆動（hinge / slide）
//                                            universal は speed / position で target="1 本目 2 本目"
//                                            （十字軸 = フレームの X・Y。外部の物理プラグインだけ）
//              maxforce=".."             ... speed / position モータの力の上限
//                                            （N·m・N。0 = 力を出さない。外部の
//                                            物理プラグインだけ。Chrono は無視）
//              stiffness damping         ... ばね・ダンパ（spring / hinge / slide）
//              breakforce=".."           ... この反力 (N) を超えたら外れる
//              breakmode="total|lateral" ... 破断の判定に使う反力（lateral = 軸方向の
//                                            成分を除いた大きさ。既定 total = 全体）
//              enabled="false"           ... 外して始める（制御器の joint:<名前>.enabled で戻す）
//              ratio anchor2 axis2       ... gear（epicyclic="true" = body2 が内歯車。
//                                            遊星歯車のリングギヤ）、pitch ... screw
//              rotstiffness rotdamping   ... bushing の回転剛性・減衰
//              points="x y z x y z .." tension twist="free|lock"  ... spline（点列を通る
//                                            3 次の曲線に body1 の anchor を沿わせる。axis = 接線に
//                                            揃える向き、motor は speed（m/s）、range は曲線の端から
//                                            外へ出られる m。外部の物理プラグインだけ）
//              points="x y z .." via="world body1 body2 .." distance  ... rope（点列を順に通る
//                                            縄。点ごとの持ち主が via、途中の点は摩擦なしで滑る
//                                            アイ / 滑車。区間の長さの和が distance（0 = 張ったときの
//                                            和）を超えないよう引くだけ。外部の物理プラグインだけ）
//              compliance="lin rot" compliancedamping=".."  ... 拘束の柔らかさ
//                                            （m/N・rad/(N·m)、減衰の時定数 s。
//                                            外部の物理プラグインだけ。Chrono は無視）
//              slack="lin rot"            ... 拘束の遊び（m・度。張った姿勢から ±この量まで
//                                            自由。weld / hinge / slide / cylindrical。
//                                            外部の物理プラグインだけ。Chrono は無視）/>
//                type は weld / hinge / ball / slide / distance に加えて
//                universal / cylindrical / planar / pointline / pointplane /
//                gear / screw / spring / bushing（Chrono の ChLink* / ChLoad*）
//     </equality>
//     <events>  <event name="pickup"/>  </events>   ... ワールドに付ける
//     <control>
//       <controller formula="arm_pid" period="0.01" enabled="true"/>
//                                    ... 制御器（Simulink のブロック線図に相当）。
//                                        <asset> の <formula> を名前で参照し、
//                                        シミュレート中に period 秒ごと（0 = 毎
//                                        ステップ）に回す。式の in / out の name が
//                                        センサ / アクチュエータ
//                                        （control/ControlSignals.h）
//       <param name="throttle" value="1" min="0" max="1"/>
//                                    ... パラメータ。式からはセンサ param:<name>
//                                        で読み、ブラウザのスライダーでシミュレート
//                                        中に変えられる（value は min..max に丸める）。
//                                        label = 表示名、step = 刻み（0 = 自動。
//                                        0..1 で step 1 はスイッチ。options="A|B|C"
//                                        なら選択肢 = 値は項目の番号）
//       <chart title="トルク" signals="dyno/scope:torque_Nm dyno/scope:rpm" span="10"/>
//                                    ... 制御盤のグラフ。signals は「計算式/入出力の
//                                        名前」の並び、span は表示幅 (s、0 = 全部)
//       <table name="quake" file="data/quake.csv" rate="100" time="" loop="false"
//              outside="hold" columns=""/>
//                                    ... 時系列の表（CSV）。式からはセンサ
//                                        table:<name>.<列名> で、再生時刻の値を線形
//                                        補間して読む（読み手は control/TableData）。
//                                        file は assets/ 相対の .csv / .tsv / .txt、
//                                        rate = サンプリング周波数 Hz（0 = 自動）、
//                                        time = 時刻の列の名前（空 = 自動）、outside =
//                                        範囲の外の値（hold = 端の値 / zero = 0）、
//                                        columns = 見出しの無いファイルの列の名前
//                                        （空白区切り。例 "NS EW UD"）
//     </control>
//   </wizengine>
//
//   * 角度は全部「度」。<body euler> と <light euler> はエディタが持つ
//     オイラー角（R = Rz*Ry*Rx）そのもの。
//   * geom の size は MuJoCo と同じ「半分の寸法」: box は各辺の半分、
//     sphere / mesh は半径。BodyDesc は辺の長さで持つので、ここで 1/2 する。
//   * <geom type="mesh" mesh="apple"> は <asset> の <mesh> を名前で参照する。
//     file は assets/ からの相対パス（".." と絶対パスは弾く）。見た目の
//     大きさは <mesh scale>、当たり判定の大きさは geom の size / collision。
//     file が .ply ならガウシアンスプラッティング（3DGS）として読む（書き方は同じ）。
//     collision="none" はメッシュ形状だけに書ける = 見た目だけの物（物理では形の無い
//     フレーム。スキャンした部屋・背景向き。動かさないなら fixed="true" も書く）。
//   * <visual> は MuJoCo と同じ「見え方の設定」の置き場だが、中身は
//     Filament の語彙（後処理・露出・トーンマップ）。節を書かない文書は
//     既定値 = これまでの見た目で開く。材質は <geom> / <part> の属性
//     （roughness / metallic / reflectance / clearcoat / emissive）で、
//     書かなければ従来どおりの艶消しになる。
//   * <ground> と <environment> は worldbody 直下の単一要素（WizEngine の
//     語彙）。ground の size / visual は半分の広さ（物理の床と見える地面）、
//     texture / hdr は assets/ 相対パス。節を書かない文書は既定値で開く。
//     <environment sky="env/x.hdr" skyintensity="2000"> で背景だけ別のパノラマに
//     できる（skybox="true" のとき。光と映り込みは hdr のまま）。室内のシーンで
//     「光は室内の環境マップ、窓の外は空」と分けるための口。skyintensity は
//     背景の明るさ（intensity と同じ単位、0 / 書かない = intensity と同じ）。
//     地面はシーンの 1 オブジェクトで、削除すると <ground enabled="false">
//     が残る（見える地面も物理の床も無し。enabled は false のときだけ書く）。
//     置き場所は pos（床の面の中心）と euler（度。傾けると斜面の床）。
//     テレインも euler（度、回転の中心は pos）を持つ。どちらも既定値なら
//     書かない（従来の文書はそのまま = 原点・回転なし）。
//   * <terrain> も worldbody 直下の単一要素（WizEngine の語彙）。中身
//     （高さ格子・大きさ）は別ファイル
//     assets/terrains/<data>.terrain で、文書はその名前（data）と背番号
//     （guid）・pos（X / Z が中心・Y が最低点）・表面だけを持つ。節を
//     書かない文書はテレイン無し（hasTerrain = false）で、書き出しにも
//     <terrain> は出ない。
//     **旧形式**（data 属性の無い <terrain>。size（全幅）/ resolution /
//     height と seed / octaves / gain / lacunarity / scale のノイズを属性に
//     持つ）も読める: 値は terrainLegacy に入り、読込側が一度生成して開く。
//     書き出しは常に新形式（次の保存で移る）。<terrain/> だけは既定の
//     大きさで平ら。新形式に旧属性が混ざっていたら警告して無視する（例外は
//     texture / tile: 警告せず読み、読込側が .terrain の層 0 へ取り込む）。
//   * 色は rgba="r g b a"（リニア値、a は今は常に 1）。
//   * body1 / body2 は名前でも番号でも書ける。"world" と -1 が地面。
//     保存側は名前が一意ならその名前、そうでなければ番号を書く。
//   * イベントグラフは MuJoCo に無い WizEngine の拡張。中身（ノードと
//     ワイヤー）は <asset> の <event name="..."> に「イベントアセット」
//     として置き、<body> の中の <event name="..."/> か、ルートの <events>
//     の <event name="..."/> で**付けて**初めて動く（Unity のスクリプトと
//     同じ関係）。1 つのオブジェクトに何本でも付けられる。ノードの
//     target / other はオブジェクト・ライト・カメラの番号で、-1 は
//     「明示しない」= 付いている相手（EditorTypes.h の NodeDesc 参照）。
//     旧形式（<events> の直下に <node> / <wire> を並べた文書）も読める:
//     "events" という名前のアセットに入れてワールドへ付ける。
//     モーションの切り替え: <node type="playAnim" clip="名前" mode="once|loop|hold"
//     fade="0.25" restart="false"/>（clip が空 = <part anim> へ戻す）と、終わりの
//     トリガー <node type="onAnimEnd" clip="名前"/>（空 = どれでも）。
//     触れたトリガー: <node type="onTouch" source="mouse|touch|hand"
//     gesture="enter|leave|stroke" distance="0.15"/>（distance は stroke の 1 回ぶん）。
//     見ている人との距離: <node type="onNear" when="enter|leave" distance="1.5"/>。
//     制御器の変数へ書く: <node type="setVar" var="名前" value="1" add="false"/>。
//     キーボード / パッド: <node type="onKey" key="space" when="press|release|hold"/>、
//     <node type="onPad" button="a" pad="1" when="press"/>（key / button / pad を省くとどれでも）。
//     スティックなどの量は button の代わりに axis="lx"（onHand は axis="stickx"）。
//     HMD のコントローラ: <node type="onHand" hand="right" button="a" when="press"/>。
//     アプリの操作: <node type="appControl" do="pause|reset|slower|faster|mute|opentable|quit"
//     table="名前"/>（table は opentable だけ）。キーでカメラを動かす: cameraRotate / cameraPan /
//     cameraZoom の step="右 上"（度 / px / 刻み。押している間は 1 秒あたり）。
//
// ---- 拡張の手順（新しい値を足すとき）---------------------------------------
// この文書は今後も節・属性が増えていく前提。足すときの決まりはこれだけ:
//
//   属性を 1 個足す:  EditorTypes.h の構造体にメンバを足す →
//     SceneDocument.cpp の「書き出し関数」と「読み込み関数」の対
//     （bodyElement / bodyFromXml のように必ず隣り合わせ）を両方直す。
//     読み込みは必ず既定値付きで書く（無い属性 = 既定値）。これで
//     属性を足しても古い文書はそのまま読めるし、新しい文書を古い版が
//     読んでも知らない属性を無視するだけで壊れない。
//   節（要素）を 1 個足す:  SceneDocument にベクタ（と、空と無指定を
//     区別したいなら has フラグ）を足す → toXml / fromXml に節の読み書き →
//     fromXml の「知っている節の一覧」（未知の節を警告する箇所）へ名前を足す。
//   kSceneDocVersion を上げる:  読めなくなる変更（属性の意味を変える・
//     消す）をしたときだけ。足すだけなら上げない - 新旧の相互読みを保つ。
//
// ---- 読み取りの約束 ---------------------------------------------------------
// 読み取りは失敗しない（欠けた属性・型違いは既定値）。ただし「黙って別の
// 意味になる」内容 - 未知の節・種類名の打ち間違い・見つからない body 参照・
// 入れ子 body・零ベクトルの軸・不正なワイヤーなど - は warnings に文で集める。
// 呼び出し側（シーン読込）はそれをログとステータスに出す。手で書いた XML の
// 打ち間違いを、動かして首をかしげる前に気付けるようにするため。
namespace wizengine {
namespace editor {

// 文書バージョン。1〜3 は旧 JSON 形式（読み込みのみ対応）、4 から XML が正。
constexpr int kSceneDocVersion = 4;

// 旧形式の <terrain> の属性。読み込みだけで使い、書き出さない。
// 新形式か旧形式かを決めるのは fromXml の 1 か所だけで、結果は used に残る
// （読込側は used だけを見る）。新形式では既定値のまま。
struct TerrainLegacyDesc {
    // 旧形式（互換読込）として読んだか。検査を通った data が空でなければ
    // 新形式（false）、それ以外（data が無い・空・不正）は旧形式（true）。
    // 大きさ（size / resolution / height）は持たない: 旧形式でも
    // SceneDocument::terrain の実行時の値に読む（同じ値を 2 か所に置かない）。
    bool used = false;
    TerrainNoiseParams noise;
    // 旧属性（大きさかノイズ）が 1 つでも書いてあったか。true なら noise で
    // 生成する（書いていないノイズの属性は既定値 = 以前の版と同じ丘）。
    // false（<terrain/> や表面だけの <terrain>）は平ら。
    bool hasNoise = false;
    // 旧属性 <terrain texture tile>（以前の版は新形式でも書いていた）。used とは
    // 独立で、新旧どちらの形式でも読む。どちらかの属性が書いてあれば hasSurface。
    // 層の定義はいまは .terrain が持つので、読込側（Scene::adoptLegacySurface）が
    // 層 0 へ取り込む。texture は検査済み（不正なパスは警告して空）。tile は
    // 書いてあるときだけ値を持つ（無ければ層の既定のまま = 既定値をここに持たない）。
    bool hasSurface = false;
    std::string texture;
    std::optional<double> tile;
};

struct SceneDocument {
    std::string model;  // <wizengine model="...">。ふつうは保存名
    SimSettings sim;
    RenderDesc render;  // <visual>（描画品質・露出・トーンマップ）
    // 画面に重ねる目印（<visual> の <marks>）。絵づくりのプリセットで変わる物では
    // ないので RenderDesc には入れない（実行時の値は GizmoSettings::marks）。
    ViewMarks marks;
    std::vector<MeshAssetDesc> meshes;  // <asset> の <mesh> 宣言
    GroundDesc ground;
    EnvironmentDesc environment;
    // テレイン（<worldbody> の <terrain>）。hasTerrain が false なら無し。
    // terrainLegacy.used なら旧形式（または名前の無い <terrain>）で、大きさは
    // terrain の実行時の値、ノイズは terrainLegacy にある。
    TerrainDesc terrain;
    TerrainLegacyDesc terrainLegacy;
    std::vector<LightDesc> lights;
    std::vector<CameraPose> cameras;
    std::vector<BodyDesc> bodies;
    std::vector<JointDesc> joints;
    // 1 次元のシャフト網（最上位の <shafts>、約束 v35）。軸が無ければ無し。
    ShaftsDesc shafts;
    // ケーブル（<worldbody> の <cable>）。端の bodyA / bodyB はオブジェクト
    // 番号（-1 = 地面、-2 = 自由端）。
    std::vector<CableDesc> cables;
    // パーティクルのエミッタ（<worldbody> の <emitter>）。body はオブジェクト
    // 番号（-1 = ワールド）。物理には関わらない見た目だけの物。
    std::vector<EmitterDesc> emitters;
    // 布（<worldbody> の <cloth>。document/ClothTypes.h）。body はオブジェクト番号
    // （-1 = ワールド）。見た目だけの物で、剛体とは力をやり取りしない。
    std::vector<ClothDesc> cloths;
    // オーディオ（<worldbody> の <audiosource> と <audiolistener>。document/AudioTypes.h）。
    // 音源の body はオブジェクト番号（-1 = ワールド）。リスナーは単一要素で、節が無い
    // = 各ページのカメラが耳（hasAudioListener が false）。
    std::vector<AudioSourceDesc> audioSources;
    bool hasAudioListener = false;
    AudioListenerDesc audioListener;
    // 水面（<worldbody> の <water>）と流体粒子（<fluid>）。どちらも単一要素で、
    // 節が無い = 無い（hasWater / hasFluid が false）。
    WaterDesc water;
    FluidDesc fluid;
    // イベントアセット（<asset> の <event>）と、ワールドに付いているぶん
    // （ルートの <events>）。オブジェクトに付いているぶんは BodyDesc::events。
    std::vector<EventAssetDesc> eventAssets;
    std::vector<std::string> worldEvents;
    // 計算式アセット（<asset> の <formula>）。車両のタイヤが名前で参照する。
    std::vector<wizengine::formula::FormulaGraphDesc> formulas;
    // プレハブ（<asset> の <prefab>）。<body> の <prefab name/> が名前で参照する。
    // 部品の size は BodyDesc と同じ「全長」（geom の半寸法とは違う）。
    std::vector<PrefabDesc> prefabs;
    // ノード＆ビーム構造（<asset> の <nodebeam>。nodebeam/NodeBeamTypes.h）。<body> の
    // <nodebeam name/> が名前で参照する。file があればグローバル（assets/nodebeams/）。
    std::vector<wizengine::nodebeam::NodeBeamDesc> nodebeams;
    // 制御器（ルートの <control> の <controller>）。計算式アセットを名前で
    // 参照し、シミュレート中に回す（control/ControlSignals.h の信号名）。
    std::vector<ControllerDesc> controllers;
    // 制御器のパラメータ（<control> の <param>）。式からは param:<名前>。
    std::vector<ParamDesc> params;
    // 制御盤のグラフ（<control> の <chart>）。
    std::vector<ChartDesc> charts;
    // 時系列の表（<control> の <table>。CSV の列を table:<名前>.<列名> で読む）。
    std::vector<TableDesc> tables;
    // 遊星歯車式 AT（<control> の <transmission>、transmission/AtXml.h）。
    // シミュレート中に ControlComponent が回し、制御器から trans:<名前>.<量> で読み書きする。
    std::vector<wizengine::transmission::AtDesc> transmissions;
    // 組ごとの置き直し（<control> の <jump>。EditorTypes.h の JumpDesc）。
    std::vector<JumpDesc> jumps;
    // UI（ui/UiTypes.h）: フォントと UI アセット（<asset> の <font> / <ui>）、
    // Canvas（<worldbody> の <canvas>）。節が無ければ空（既定のフォントは読込側）。
    std::vector<ui::FontAssetDesc> fonts;
    std::vector<ui::UiAssetDesc> uiAssets;
    std::vector<ui::CanvasDesc> canvases;
    // 「節が無い」と「空の節」の区別。ライト / カメラ / イベントの節を持た
    // ない文書（旧 v1 の保存や手書きの最小 XML）は初期構成へ戻す意味に
    // なるので、空配列と同じにはできない。
    bool hasSim = false;
    bool hasVisual = false;
    bool hasGround = false;
    bool hasEnvironment = false;
    // テレインは「節が無い = 無い」（既定の構成へ戻す意味ではない）。
    bool hasTerrain = false;
    bool hasWater = false;
    bool hasFluid = false;
    bool hasLights = false;
    bool hasCameras = false;
    bool hasEvents = false;
};

// ---- XML -------------------------------------------------------------------
xml::Element toXml(const SceneDocument& doc);
std::string toXmlText(const SceneDocument& doc);
// 読み取りは失敗しない（欠けた属性は既定値）。ルート要素名は問わないので、
// <wizengine> でも <mujoco> でも同じように読める。
// warnings を渡すと、既定値へ落とした「怪しい中身」（上の「読み取りの約束」
// 参照）が文で入る。
SceneDocument fromXml(const xml::Element& root,
                      std::vector<std::string>* warnings = nullptr);
// テキストから。XML として壊れている場合だけ false（error に行番号付きの理由）。
bool parseXml(const std::string& text, SceneDocument& out, std::string& error,
              std::vector<std::string>* warnings = nullptr);

// ---- イベントライブラリのファイル（assets/events/<名前>.xml）----------------
// 共通化したイベントアセット 1 個ぶん。中身はシーンの <asset> の <event> と
// 同じ書式で、ルートが <event name="..."> になっただけ:
//   <event name="follow_car">
//     <node id="1" type="onUpdate" pos="40 60"/> ... <wire from="1" to="2"/>
//   </event>
// シーンの XML は <event name="follow_car" file="events/follow_car.xml"/> で
// 参照する（中身はファイルが正。読込側の Scene がファイルを読んで入れる）。
// ノードの対象番号（オブジェクト / ライト / ジョイント）はどのシーンで使うか
// 分からないので読み込みで範囲を見ない - 共通化するスクリプトは対象を書かない
// （-1 = 付けた相手 / トリガーが渡した物）のが前提。カメラはスロット番号なので
// どのシーンでも同じ意味。
std::string eventAssetToXmlText(const EventAssetDesc& asset);
// 名前はルートの name 属性（正規化済み。空もありうる = 呼び手がファイル名で補う）。
// file は空で返す。XML として壊れている場合だけ false。
bool parseEventAssetXml(const std::string& text, EventAssetDesc& out, std::string& error,
                        std::vector<std::string>* warnings = nullptr);

// ---- 計算式・プレハブのライブラリのファイル ------------------------------------
// グローバル（全シーンで使える）の計算式は assets/formulas/<名前>.xml、プレハブは
// assets/prefabs/<名前>.xml。中身はシーンの <asset> の <formula> / <prefab> と
// 同じ書式で、ルートがその要素になっただけ。シーンの XML は file 属性の参照だけを
// 書く（イベントライブラリと同じ流儀）。プレハブのファイルには、メッシュの部品が
// 使う <mesh name file scale/> の宣言も入れる（どのシーンで読んでも同じ見た目。
// 読む側のシーンに同じ名前の宣言が無ければ足す）。
std::string formulaToLibraryXmlText(const formula::FormulaGraphDesc& graph);
bool parseFormulaLibraryXml(const std::string& text, formula::FormulaGraphDesc& out,
                            std::string& error, std::vector<std::string>* warnings = nullptr);
std::string prefabToLibraryXmlText(const PrefabDesc& prefab,
                                   const std::vector<MeshAssetDesc>& sceneMeshes);
bool parsePrefabLibraryXml(const std::string& text, PrefabDesc& out,
                           std::vector<MeshAssetDesc>& meshes, std::string& error,
                           std::vector<std::string>* warnings = nullptr);

// ---- UI のノード（SetUiProp）の値の欄 ------------------------------------------
// NodeDesc の欄 ⇄ ui::NodeFieldValues の詰め替え（唯一の定義。ui はノードの型を知らない）。
// 読込の確かめ（SceneDocument）・実行（Scene）・ノードエディタの既定値（scene/UiJson）が使う。
ui::NodeFieldValues uiNodeFields(const NodeDesc& n);
// in の値を n の欄（value / vec / color / text）へ入れる（ほかの欄は触らない）。
void setUiNodeFields(NodeDesc& n, const ui::NodeFieldValues& in);

// ---- 旧 JSON 文書（version 1〜3）--------------------------------------------
// 既に保存してある assets/scenes/*.json を読むための取り込み口。書き出しは
// もう JSON では行わない（保存は常に XML）。
SceneDocument fromLegacyJson(const nlohmann::json& doc);

}  // namespace editor
}  // namespace wizengine
