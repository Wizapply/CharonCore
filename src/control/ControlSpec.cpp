#include "control/ControlSpec.h"

#include <sstream>
#include <vector>

#include "control/ControlSignals.h"

namespace wizengine {
namespace control {

namespace {

std::string joinNames(const std::vector<std::string>& v) {
    std::string s;
    for (const auto& n : v) s += (s.empty() ? "" : " ") + n;
    return s;
}

}  // namespace

std::string controlSignalSpecText() {
    std::ostringstream o;
    o << "\n## 信号（制御器の入力 = センサ・出力 = アクチュエータ）\n"
         "入力は代入しない名前、出力は左辺に書く名前。<名前> はシーンの body / joint などの name。"
         "単位は SI、角度は rad。\n\n"
         "| 信号 | 読む（センサ） | 書く（アクチュエータ） |\n|---|---|---|\n";
    struct Row {
        const char* pattern;
        Source source;
        const char* note;
    };
    const Row rows[] = {
        {"body:<名前>.<量>", Source::Body, "物の状態（ワールド。rx ry rz は R = Rz Ry Rx のオイラー角 = Y 軸まわり ±90° で特異点、qw qx qy qz は四元数）/ 力・トルク（l… はローカル）"},
        {"joint:<名前>.<量>", Source::Joint, "body1 を body2 から見た軸まわり / 軸方向（開始時 0）。target はモータの目標値"},
        {"vehicle:<名前>.<量>", Source::Vehicle, "車両（<vehicle> を持つ物）"},
        {"shaft:<名前>.<量>", Source::Shaft, "物理プラグインのシャフト網（約束 v52）。読む: 軸の w angle、書く: <gear name> の ratio・<clutch name> の torque・<combustionengine name> の throttle"},
        {"trans:<名前>.<量>", Source::Transmission, "遊星歯車式 AT（要素・軸ごとの torque_<要素> rpm_<軸> なども読める）"},
        {"air:<量>", Source::Air, "空気（書いている間だけ文書の値より勝つ）"},
        {"gravity:<量>", Source::Gravity, "重力場の中心・強さ"},
        {"ray:<名前>.<量>", Source::Ray, "線分の当たり（始点・向き・長さを書いて、当たりを読む）"},
        {"view:<viewer|camN>.<量>", Source::View, "見ている人の目（viewer = HMD の頭か、見ているカメラ。camN = スロット N のカメラ）。前 = ローカルの -Z、hmd は HMD の頭なら 1"},
        {"hand:<left|right>.<量>", Source::Hand, "XR の手の握り（見失っている間・HMD が無いときは tracked = 0 でほかも 0）。grab は握りボタン"},
        {"emitter:<名前>.<量>", Source::Emitter, "パーティクルの量（粒子 / 秒）"},
        {"audio:<名前>.<量>", Source::Audio, "音源（play は 0.5 をまたいで再生 / 停止、trigger は立ち上がりで一発）"},
        {"contact:<名前>:<名前>.<量>", Source::Contact, "2 体の接触を切る / 戻す・触れているか（world = 地面、touching は名前の頭が同じ物の組も）"},
    };
    for (const Row& r : rows) {
        o << "| `" << r.pattern << "` | " << joinNames(sensorQuantities(r.source)) << " | "
          << joinNames(actuatorQuantities(r.source)) << " |\n";
    }
    o << "\n| 信号 | 説明 |\n|---|---|\n";
    for (const Row& r : rows) o << "| `" << r.pattern << "` | " << r.note << " |\n";
    o << "| `time` | シミュレート開始からの時間（読む） |\n"
         "| `param:<名前>` | 制御盤のパラメータ（読む / 書く = 値が変わったときだけ） |\n"
         "| `var:<名前>` | 制御器の間で共有する変数（読む / 書く。最初は 0、開始・Reset で 0） |\n"
         "| `table:<名前>.<列名>` | CSV の時系列の今の値（読む）。`table:<名前>.time` は再生時刻（読む / 書く）、`.duration` は長さ、`.changes` は走行中に CSV が替わった回数 |\n"
         "| `key:<名前>` | キーを押した回数（読む。押した瞬間は `increased(key:space)`） |\n"
         "| `key:<名前>.down` | キーを押している間は 1、離すと 0（読む） |\n"
         "| `ui:<Canvas>:<ボタン>.clicks` | UI のボタンを押した回数（読む。押した瞬間は `increased(ui:menu:start.clicks)`） |\n"
         "| `table:<名前>.open` `app:quit` | 立ち上がりで CSV を選ぶダイアログを開く / アプリを終える（書く。Window / OpenXR モードだけ） |\n"
         "| `drive:throttle` `drive:brake` `drive:steer` `drive:handbrake` | 運転の入力（W / S / A / D・Space・ゲームパッド。読む。steer は + が左） |\n"
         "| `shm:<名前>` | 共有メモリのチャンネル（読む / 書く） |\n"
         "| `scope:<ラベル>` | スコープとグラフに出すだけ（書く） |\n"
         "| `audiogroup:<グループ>.volume` | 音源のグループの音量の倍率（書く） |\n"
         "| `ui:<Canvas>:<要素>.<性質>` | UI の要素の性質（visible alpha enabled …、書く） |\n"
         "| `scene:reset` `scene:freeze` `xr:recenter` | 立ち上がりで Reset / 0.5 より大きい間止める / HMD の視点合わせ（書く） |\n"
         "| `scene:pause` `scene:stop` | 立ち上がりで一時停止 / シミュレートを止めてエディタへ（エディタの無い起動では一時停止）（書く） |\n"
         "| `message:<名前>` | 立ち上がりでイベントのトリガー onMessage へ合図を送る（書く） |\n"
         "| `assert:<ラベル>` `check:<ラベル>` | 真であるべき条件（書く）。偽になった瞬間にログとステータスへ知らせ、assert は一時停止もする |\n";
    return o.str();
}

}  // namespace control
}  // namespace wizengine
