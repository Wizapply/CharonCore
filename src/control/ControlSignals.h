#pragma once

#include <string>
#include <vector>

// 制御器（ノード式をブロック線図として回すもの）の信号名。
//
// ノード式の in / out ノードの name が「シーンのどこを読むか / どこへ書くか」
// を表す。Chrono も Filament も知らない純粋な解析で、実際に値を読み書き
// するのは ControlComponent。単位はすべて SI（m, s, rad, N, N·m）- 文書の
// 角度は度だが、制御の信号は rad で統一する（Simulink と同じ）。
//
// ---- センサ（in ノードの name）-----------------------------------------------
//   time                       … シミュレート開始からの時間 (s)
//   body:<名前>.<量>           … オブジェクトの状態
//       x y z                  … 位置 (m、ワールド)
//       vx vy vz               … 速度 (m/s、ワールド)
//       wx wy wz               … 角速度 (rad/s、ワールド)
//       rx ry rz               … 姿勢のオイラー角 (rad、R = Rz*Ry*Rx。エディタの
//                                回転欄と同じ並び。向きが Y 軸まわりに ±90° のあたり（例: 車が
//                                ±X を向く）は特異点で値が乱れる = 姿勢から向きのベクトルを組み直すなら
//                                下の四元数を使う)
//       qw qx qy qz            … 姿勢の四元数（ワールド、|q| = 1。特異点が無い。ローカルの
//                                ベクトル v は q v q* で回す）
//       speed                  … 速さ |v| (m/s)
//       vfwd vlat              … 自分の向きで見た速度: 前（-Z）/ 右（+X）(m/s)
//   joint:<名前>.<量>          … ジョイント（body1 を body2 から見た相対運動、
//                                軸はジョイントの axis）
//       angle rate             … 軸まわりの角度 (rad、開始時 0。連続) / 角速度 (rad/s)
//       pos vel                … 軸方向の変位 (m、開始時 0) / 速度 (m/s)
//       force torque           … 拘束の反力 (N) / 反トルク (N·m)（大きさ）
//   vehicle:<名前>.<量>        … 車両（<vehicle> を持つオブジェクト）
//       speed rpm gear         … 前向きの速さ (m/s) / エンジン回転 / ギア (-1 = R)
//   trans:<名前>.<量>          … 遊星歯車式 AT（文書の <control><transmission>）
//       engine_rpm turbine_rpm output_rpm wheel_rpm   … 回転数 (rpm)
//       engine_torque load_torque turbine_torque input_torque output_torque axle_torque
//                              … トルク (N·m)。load_torque = AT がエンジンから取ったぶん
//       gear target_gear shifting phase ratio … 段（-1 = R、0 = N / P）・変速中・相
//       tc_speed_ratio tc_torque_ratio tc_slip lockup lockup_slip … トルコン
//       speed speed_kmh accel efficiency torque_request line_pressure power_in power_out
//       torque_<要素> pressure_<要素> slip_<要素> rpm_<軸>   … 要素ごと・軸ごと
//   param:<名前>               … 制御器のパラメータ（文書の <control><param>）。
//                                ブラウザのスライダーでシミュレート中に変えられる
//   var:<名前>                 … 変数（下の「変数」）。今の値
//   shm:<名前>                 … 共有メモリのチャンネル（src/shm/、config.json の sharedMemory）。
//                                外のプログラムが書いた今の値（無ければ作って 0）
//   key:<名前>                 … キーボードのキーを押した回数（シミュレートの開始・Reset から。
//                                ブラウザ・Window の窓が押した瞬間に 1 回数える = 押しっぱなしは
//                                1 回）。名前は小文字の英数字と _（space enter escape left s 1 …
//                                = core/KeyName.h）。押した瞬間は「増えたか」で見る:
//                                go = key:space > delay(key:space)
//                                （delay の最初の値は 0。開始・Reset で回数も 0 に戻るので揃う）
//   key:<名前>.down            … 押している間は 1、離すと 0。回数とは独立。
//   ui:<Canvas>:<ボタン>.clicks … UI のボタンを押した回数（開始・Reset から。key: と同じく
//                                押した瞬間は increased(ui:menu:start.clicks)）
//   drive:<量>                 … 運転の入力（ブラウザの W / S / A / D・Space・ゲームパッド、Window の
//                                窓のキー = drive コマンドの最後の値）。throttle brake handbrake は
//                                0..1、steer は -1..1（+ = 左）。<vehicle> の無い車（ジョイントと
//                                制御器で組んだ車）を運転するための口
//   table:<名前>.<列名>        … 時系列の表（文書の <control><table>。CSV の列。
//                                control/TableData）の、再生時刻での値（線形補間。
//                                列名は大文字小文字を区別しない）
//   table:<名前>.time duration … 再生時刻 (s) / 表の長さ (s)（同じ名前の列より優先）。
//                                再生時刻は、どの制御器も table:<名前>.time を書いて
//                                いなければシミュレート開始からの時間（time と同じ）
//   table:<名前>.changes       … この走行（開始・Reset から）の間に CSV が替わった回数。
//                                替えた瞬間は increased(table:<名前>.changes)（読み込みは
//                                scene/TableImport。式の状態は続くので、始め直すかどうかは
//                                式が決める）
//   air:<量>                   … いまの空気（文書の <option> + 制御器が書いた値）
//       density                … 実際に使っている密度 (kg/m³、0 = 空気抵抗なし)
//       temperature humidity   … 気温 (℃) / 相対湿度 (%)
//       pressure local_pressure altitude … 海面気圧 / その場の気圧 (Pa) / 標高 (m)
//       wind_x wind_y wind_z   … 風 (m/s、ワールド)
//       drag lift magnus       … 抗力・揚力・マグヌスの倍率
//   gravity:<量>               … いまの重力場（文書の <option gravityfield ...> + 制御器が
//                                書いた値）
//       cx cy cz               … 場の中心 (m、ワールド)
//       strength               … 場の強さ（point = m/s²、linear = 1/s²）
//   ray:<名前>.<量>            … 線分の当たり（線分は下のアクチュエータ ray: で決める）。
//                                読んだときに直前の物理ステップの後の姿勢で全部のボディに当て、
//                                一番近い当たりを返す（同じステップで線分が変わらなければ使い回す）。
//                                テレイン（<terrain>）は当てない
//       hit                    … 当たったら 1、無ければ 0（このとき下の量は 0）
//       dist                   … 始点から当たった点までの距離 (m)
//       px py pz               … 当たった点 (m、ワールド)
//       nx ny nz               … 当たった面の外向きの単位法線（始点の側を向く、ワールド）
//   contact:<名前>:<名前>.touching … 2 体（または組）が直前の物理ステップで触れていたら 1、無ければ 0
//                                （物理の接触の報告 = PhysicsWorld::activeContactPairs をそのまま見る。
//                                ステップごとに 1 度だけ読む）。名前はオブジェクトの name、world は地面。
//                                その名前のオブジェクトが無いときは、名前がその文字で始まる物を全部
//                                1 つの組にする（例: contact:ball:t.touching = ball と t で始まる物のどれか）
//
//   view:<だれ>.<量>           … 見ている人の目。<だれ> は viewer = 見ている人（HMD を使っていれば
//                                頭、窓モードは最後に操作した窓のカメラ、web・バッチはカメラ 0）か、
//                                cam0 cam1 … = そのスロットのカメラ（HMD で見ているカメラなら頭）
//       x y z                  … 目の位置 (m、ワールド。HMD は両目の中点)
//       qw qx qy qz            … 向き（body: と同じ並び。前 = ローカルの -Z、上 = +Y）
//       hmd                    … HMD の頭の値なら 1、カメラの値なら 0
//   hand:<左右>.<量>           … XR の手（left / right）。見失っている間・HMD の無い起動では
//                                tracked = 0 で、ほかも 0（四元数は qw = 1）
//       tracked                … 握りの姿勢が分かるとき 1
//       x y z / qw qx qy qz    … 握りの中心 (m、ワールド) と向き（前 = -Z）
//       vx vy vz               … 握りの速度 (m/s、ワールド。取れなければ 0)
//       grab                   … 握りボタンを押している間 1
//                                view: と hand: は、1 つのステップの中では何度読んでも同じ瞬間の値
//
// ---- アクチュエータ（out ノードの name）-------------------------------------
//   joint:<名前>.target        … モータの目標値（speed = rad/s or m/s、
//                                position = rad or m、force = N·m or N）
//   joint:<名前>.enabled       … ジョイントを外す / 戻す（0.5 以下 = 外す: 拘束もモータ・ばねの力も
//                                掛けない、0.5 を超える = 張ったときのつなぎ方のまま戻す。物理プラグインの
//                                約束 v25）。0.5 をまたいだときだけ切り替える。最初の状態は文書の
//                                <joint enabled>、開始・Reset でそれに戻る。破断したものは戻らない。
//                                つないだ物の組から 1 つだけ切り離す、など（モータが無くてよい）
//   shaft:<部品>.ratio / torque / throttle … プラグインのシャフト網の部品（<gear name> の比 ω_b = ratio ω_a、
//                                <clutch name> の伝えるトルクの上限 N m = b の無いクラッチならブレーキ、
//                                <combustionengine name> のスロットル 0〜1）を書く（約束 v52）。書いた値は
//                                次の刻みから、文書の時刻表（ratios / torque / throttle）に代わって効く
//   contact:<名前>:<名前>.enabled … 2 体の間の接触を切る / 戻す（0.5 以下 = 切る: 次の物理ステップから
//                                その 2 体は当たらず、その刻みに見つかった接触点も捨てる。0.5 を超える
//                                = 元どおり当てる。物理プラグインの約束 v30）。0.5 をまたいだときだけ
//                                切り替える。最初は当たる状態で、開始・Reset で全部戻る。名前は
//                                オブジェクトの name、world は地面（<ground>）。名前に : は使えない。
//                                ジョイントを外した刻みだけ地面との接触を作らない、など
//   body:<名前>.fx fy fz       … 力 (N、ワールド。重心に)
//   body:<名前>.tx ty tz       … トルク (N·m、ワールド)
//   body:<名前>.lfx lfy lfz    … 力 (N、オブジェクトのローカル軸。推力など)
//   body:<名前>.ltx lty ltz    … トルク (N·m、ローカル軸)
//   body:<名前>.vx vy vz       … 速度 (m/s、ワールド)を毎ステップ書く（書かない成分は今の速度のまま）。
//   body:<名前>.wx wy wz       … 角速度 (rad/s、ワールド)。キネマティックのボディ（<body kinematic>）を
//                                動かすための口。動くボディに書くと力を無視して速度を置き換える
//   body:<名前>.enabled        … ボディを休ませる / 戻す（0.5 以下 = 休ませる: 動かず何とも当たらない、
//                                0.5 を超える = 戻す。物理プラグインの約束 v22）。0.5 をまたいだときだけ
//                                切り替える。最初の状態は文書の <body enabled>、開始・Reset でそれに戻る。
//                                壊れる物を、最初から休ませておいた部品の組へ入れ替える、など
//   vehicle:<名前>.throttle brake steer handbrake
//                              … 運転の入力（0..1、steer は -1..1 で + が左）。
//                                書いた項目だけブラウザの入力を置き換える
//   emitter:<名前>.rate        … パーティクルのエミッタ（<worldbody> の <emitter>）が
//                                このステップに出す量 (粒子 / 秒)。書いている間は
//                                文書の rate より勝つ（見た目だけ。物理に影響なし）
//   audio:<名前>.play          … オーディオソース（<worldbody> の <audiosource>）を鳴らす /
//                                止める（0.5 を下から上へまたいだら Play、上から下へ
//                                またいだら Stop。loop の音源を「回っている間だけ鳴らす」）
//   audio:<名前>.trigger       … 一発鳴らす（0.5 を下から上へまたいだら Play。下がっても
//                                止めない = PlayOneShot。燃焼・衝突のような短い音を、
//                                信号が立っている時間と関係なく最後まで鳴らす）。
//                                鳴らした**ステップの時刻**がミキサーへ渡り、音の頭は
//                                出力のサンプル位置に割り付けられる = 描画のフレームより
//                                細かい間隔（6800 rpm の点火 = 340 回 / 秒）でも並びが崩れない
//   audio:<名前>.volume pitch  … 音量・高さ（再生速度の倍率）。書いている間は文書の値より
//                                勝つ（エンジン音の高さを回転数で、など。止めると戻る）
//   audiogroup:<グループ>.volume … <audiosource group="…"> の音源を全部まとめて、文書の
//                                音量 × この値にする（例: 待機中は衝突音を 0 = 鳴らさない）。
//                                書くのをやめると戻る。SignalRef は Source::Audio・
//                                sub = "group"・target = グループの名前
//   param:<名前>               … パラメータを書き換える（制御盤のスライダーも動く。
//                                範囲は <param> の min / max で丸める。値が変わった
//                                ときだけ書く = 式が同じ値を出し続けている間は
//                                スライダーで上書きできる。保存すると残る）
//   var:<名前>                 … 変数に書く（下の「変数」）
//   shm:<名前>                 … 共有メモリのチャンネルに書く（外のプログラムが読む）。
//                                値が変わったときだけ書き、すぐ入る（var: と同じ = 一覧の下の
//                                制御器は同じステップで読む）。開始・Reset で 0 に戻さない
//                                （外のデータなので。名前は 1〜63 文字の英数字と _ - . : /）
//   table:<名前>.time          … 表の再生時刻を決める (s。最初の行 = 0)。書いている間は
//                                その値（一時停止・途中から・ボタンで始める、など）、
//                                書くのをやめたステップからシミュレートの時間に戻る。
//                                書いた値はすぐ入る（var: と同じ = 一覧の下の制御器は
//                                同じステップで、自分は次の評価で読む）
//   air:<量>                   … 空気を書き換える（シーン全体。センサと同じ量の名前、
//                                local_pressure を除く）。書いている間だけ文書の値より
//                                勝ち、止めると文書の値へ戻る（保存はされない）。
//                                temperature / humidity / pressure / altitude を書くと密度は
//                                気象条件から計算し直す（fluid/Atmosphere.h）。density を
//                                書けばそれが勝つ。後の制御器が勝つ
//   gravity:<量>               … 重力場の中心・強さを書き換える（cx cy cz strength、意味は
//                                センサと同じ）。書いている間だけ文書の値より勝ち、止めると
//                                文書の値へ戻る（保存はされない。空気と同じ）。場の種類は
//                                文書の gravityfield（point / linear）のまま = 一様な重力の
//                                シーンでは効かない（警告）。後の制御器が勝つ。動く中心へ
//                                引く場（中心を時刻の式で動かす）など
//   ray:<名前>.ox oy oz        … 線分の始点 (m、ワールド)。既定 0 0 0
//   ray:<名前>.dx dy dz        … 線分の向き（ワールド。長さは問わない、0 なら当てない）。既定 0 -1 0
//   ray:<名前>.len             … 線分の長さ (m)。既定 100
//                                書いた値は次に書くまで保持し、すぐ入る（var: と同じ = 一覧の下の
//                                制御器は同じステップで新しい線分の当たりを読む）。開始・Reset で既定へ。
//                                宣言は要らない（同じ名前を読む / 書く制御器が同じ線分を使う）。
//                                物の上の高さを測って置き直す、物が前にあるかを見る、など
//   trans:<名前>.engine_torque engine_rpm throttle brake select manual output_rpm grade couple
//                              … AT への入力（エンジントルク N·m / エンジン回転 rpm /
//                                アクセル・ブレーキ 0..1 / セレクタ 0 P 1 R 2 N 3 D 4 M /
//                                手動の段 / 台上の出力回転 rpm / 勾配 rad / 剛体との
//                                結合 1 = つなぐ 0 = 切り離す）。書いた値は次に書くまで保持
//   ui:<Canvas>:<要素>.<性質>   … UI（<canvas>）の要素の性質を書き換える（実行時だけ = イベントの
//                                setUiProp と同じ上書き。Reset・停止で設計値へ戻る）。Canvas と要素は
//                                name で指し、性質は数 1 つか真偽の物（visible alpha enabled
//                                fontSize outline wrap。真偽は 0.5 より大きいと true）。値が変わった
//                                ときだけ書く。待機中だけロゴを出す、など
//   scene:freeze               … 0.5 より大きい間、動く物を全部その場で固定する（速度 0。待機中に
//                                積み重なった物が接触の解き残しで細かく震えるのを止める）。0.5 以下へ
//                                戻すと設計の固定状態へ。開始・停止・Reset でも戻る
//   scene:reset                … シミュレートを最初から（Reset。0.5 を下から上へまたいだら 1 回。
//                                物理のループが次のパスの始めに、ブラウザの Reset と同じく
//                                置いた姿勢へ戻してジョイントを張り直す = 制御器も時刻 0 から
//                                やり直す。パラメータの値はそのまま）
//   scene:pause                … 一時停止（0.5 を下から上へまたいだら 1 回。ブラウザの ⏸ と同じ）
//   scene:stop                 … シミュレートを止めてエディタへ戻る（立ち上がりで 1 回。エディタの
//                                無い起動 = Window / XR モードでは一時停止）
//   assert:<ラベル>            … 検証: 真（0.5 より大きい）であるべき条件。偽になった瞬間（最初の評価で
//                                偽なら最初）にログ・ステータスへ知らせて一時停止する（Simulink の
//                                Assertion）。真に戻るまで次は知らせない。回数は /scene の control.asserts
//   check:<ラベル>             … assert と同じ検証だが止めない（知らせるだけ）
//   app:quit                   … アプリを終える（0.5 を下から上へまたいだら 1 回。Window / OpenXR
//                                モードだけ = 最後の窓を閉じたときと同じ終わり方）
//   table:<名前>.open          … 表の CSV を選ぶファイル選択ダイアログを開く（立ち上がりで 1 回。
//                                Window / OpenXR モードの Windows だけ。窓の O キーと同じ物）
//   xr:recenter                … OpenXR の HMD の視点を合わせる（0.5 を下から上へまたいだら 1 回。
//                                今の頭の水平位置と向きを HMD の XR カメラの足元とリグの前へ =
//                                CameraObject::xrRecenter。STAGE 空間の原点はプレイエリアの中心
//                                なので、座らせた場所へ視点を合わせるときに。HMD の無い起動では
//                                何もしない。エンジンは自分からは合わせない = いつかは式が決める）
//   message:<名前>             … イベントのトリガー onMessage へ合図を送る（0.5 を下から上へまたいだら
//                                1 回。同じステップの物理の後に発火する）。名前は英数字と _。計算式で
//                                決めた瞬間から、モーション・音・色などのアクションへつなぐための口
//   scope:<ラベル>             … 記録だけ（スコープに出る）
//
// ---- 変数（var:<名前>）----------------------------------------------------------
// 制御器の間で共有する名前付きの値。宣言は要らない（最初に書くまでは 0）。
// どの制御器からも読めて書ける（ノードエディタの「変数を読む / 変数に書く」は
// この名前の in / out ノード）。値はシミュレートの開始・Reset で 0 に戻り、
// シーンには保存しない（保存したい値は param: に書く）。
//   * 書いた値はすぐ表に入る。制御器は一覧の上から順に評価するので、上の制御器が
//     書いた値は同じステップの下の制御器が読み、下が書いた値は次のステップで読む。
//   * 式の中で var: を読むと、いつも「その式の評価を始めたときの値」（数式の
//     テキストで同じ変数に代入した後の行でも同じ）。だから自分で書く変数を読むと
//     前回の値 = 状態を持つ変数になる（var:count = var:count + 1 で評価ごとに
//     1 増えるカウンタ）。今回の値を同じ式の中で使うなら、ふつうの名前に入れて
//     から書く（c = var:count + 1 / var:count = c / … c を使う）。
//   * 出力はゼロ次ホールドなので、周期の長い制御器が書いた値は次の評価まで
//     毎ステップ書き直される。同じ変数を複数の制御器が書くと、後の制御器が勝つ。
//
// 名前は「最初の : の前」が種類、「最後の . の後」が量、その間が対象の名前
// （オブジェクト / ジョイントの name。. を含んでもよい）。
namespace wizengine {
namespace control {

enum class Source {
    Time, Body, Joint, Vehicle, Scope, Param, Emitter, Var, Transmission, Air, Audio, Table,
    Gravity, Ray, Contact, Shm, Key, Scene, Ui, Drive,
    Shaft,  // shaft:<軸>.w angle（センサ）、shaft:<部品>.ratio torque throttle（アクチュエータ、約束 v52）
    View, Hand,  // view:<だれ>.<量>・hand:<左右>.<量>（センサだけ）
};

enum class Quantity {
    None,
    // body（センサ）
    X, Y, Z, Vx, Vy, Vz, Wx, Wy, Wz, Rx, Ry, Rz, Qw, Qx, Qy, Qz, Speed, VFwd, VLat,
    // joint（センサ）
    Angle, Rate, Pos, Vel, Force, Torque,
    // vehicle（センサ）
    VehSpeed, Rpm, Gear,
    // アクチュエータ
    Target, Enabled,
    Fx, Fy, Fz, Tx, Ty, Tz, LFx, LFy, LFz, LTx, LTy, LTz,
    MeshScale,  // body:<名前>.meshscale（三角メッシュの当たりの形の倍率、約束 v45）
    Kinematic,  // body:<名前>.kinematic（1 で速度 0 のキネマティックに固める、0 で動く物へ戻す）
    Throttle, Brake, Steer, Handbrake,
    EmitRate,
    AudioPlay, AudioTrigger, AudioVolume, AudioPitch,
    // trans（センサ・アクチュエータとも。量の名前は SignalRef::sub、transmission/AtSignals が引く）
    Trans,
    // air（センサ・アクチュエータとも。量の名前は SignalRef::sub = airSensorNames の 1 つ）
    Air,
    // gravity（センサ・アクチュエータとも。量の名前は SignalRef::sub = cx cy cz strength）
    Gravity,
    // table（センサ: SignalRef::sub = 列名か time / duration。アクチュエータ: time open だけ）
    Table,
    // ray（センサ: SignalRef::sub = hit dist px.. nx..。アクチュエータ: ox.. dx.. len）
    Ray,
    // shaft（約束 v52。センサ: 軸の角速度 rad/s・回転角 rad。アクチュエータ: 歯車の比・クラッチのトルクの上限・
    // 燃焼エンジンのスロットル）
    ShaftW, ShaftAngle, ShaftRatio, ShaftTorque, ShaftThrottle,
    // view・hand（センサ。位置・向き・速度は body と同じ X.. Qw.. Vx..）
    Hmd, Tracked, Grab,
};

struct SignalRef {
    Source source = Source::Time;
    std::string target;   // オブジェクト / ジョイント / パラメータの名前、scope のラベル
    Quantity quantity = Quantity::None;
    std::string sub;      // trans: / air: / gravity: / table: の量の名前（"engine_rpm"、"temperature"、列名 …）、ui: の性質の名前、audiogroup: は "group"
};

// 解析。読めなければ false で error に理由（英語、ログ用）。
bool parseSensor(const std::string& name, SignalRef& out, std::string& error);
bool parseActuator(const std::string& name, SignalRef& out, std::string& error);

// view: の <だれ> → カメラのスロットの番号（viewer = -1）。読めなければ false。
bool viewSlot(const std::string& target, int& slot);

// UI の候補用: 種類ごとの量の名前（"x", "vx", ...）。
const std::vector<std::string>& sensorQuantities(Source source);
const std::vector<std::string>& actuatorQuantities(Source source);

}  // namespace control
}  // namespace wizengine
