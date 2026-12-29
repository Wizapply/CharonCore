#pragma once
// XR ビューアの本体（物理なし）。OpenXR のセッションを作り、シーン文書を設計の姿勢の
// まま描いて、HMD の目へ出す。Quest / Pico のスタンドアロン（Android の NativeActivity）と、
// 同じコードを PC の OpenXR ランタイム（SteamVR / Quest Link / Air Link）で確かめるための
// Windows / Linux の入口（main_desktop.cpp）が使う。
//
// 操作（コントローラ）: 左スティック = 歩く、右スティック X = 回る、Y = 上下（fly の
// シーンだけ）、左スティックの押し込み = 走る。リグは当たり判定を見ない（CharonCore の
// HMD のカメラと同じ = 頭は実際に動くので、リグだけが段差や壁で止まると体の感覚と食い違う）。
//
// **画面モード**: OpenXR が使えない（スマホ・HMD の無い PC）か forceScreen なら、呼び手の
// 窓（ANativeWindow* / HWND）へ 1 枚の絵を直接描く（CharonCore の xr モードが Window モードへ
// 落ちるのと同じ考え）。見回しと移動は呼び手が集めた入力（ScreenInput）。Quest / Pico に
// 入れる前に、Filament の Android 版・マテリアル・アセットがスマホで動くかを確かめるため。
//
// 重い処理は遅らせてよい（性能はシーン設計の責任）。ただし Android はイベント処理を
// 止めると OS に「応答なし」とされるので、呼び手の pump を毎フレーム（待っている間も）呼ぶ。
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace wizengine::xrviewer {

// 画面モードの「押す / 動かす / 離す」1 つ（スマホの指・PC の窓の左ボタン）。エンジン版は
// 押した所に物があれば掴み（Scene の pick / drag / release = ブラウザと同じ口。動かすのは
// イベントアセット pickup / pickup_touch）、無ければその指は見回しにする。物理なしの版は
// いつも見回し。
struct ScreenPointer {
    enum class Phase { Down, Move, Up };
    Phase phase = Phase::Move;
    int id = 0;               // 指の番号（マウスは 0）
    double x = 0.0, y = 0.0;  // 窓の px（左上が原点）
    bool touch = false;       // 指で触れた（OnGrab の入力の種類 touch = pickup_touch が引く）
};

// 画面モードの 1 フレームぶんの入力（呼び手が前回から溜めた量）。
// 画面モードのテスト UI（仮想スティック）1 本の今の姿。呼び手（Android の殻）が指から決め、
// ビューアが画面に円で描く（ScreenTestUi.h）。座標は窓の px（左上が原点・下へ +）。
struct ScreenStick {
    bool visible = false;  // 描く（タッチの画面だけ。PC の窓は WASD なので描かない）
    bool active = false;   // 指が載っている（false = 薄く描く）
    double baseX = 0.0, baseY = 0.0;  // 台座の中心（画面の決まった所）
    double knobX = 0.0, knobY = 0.0;  // つまみ（台座の半径の内に収めた指の所）
    double radius = 0.0;              // 台座の半径（= 倒しきりの距離）
    double runRadius = 0.0;           // この距離より遠くへずらすと走る（0 = 走らない）
    bool run = false;
};

struct ScreenInput {
    // 描くだけ（値は moveX / moveZ / run と turnX / turnY）。左下 = 移動、右下 = 回転。
    ScreenStick moveStick;
    ScreenStick turnStick;
    double turnX = 0.0;  // 回転スティック（-1..1、右 + = 右を向く）。ビューアが速さとして積分する
    double turnY = 0.0;  // 回転スティック（-1..1、下 + = 下を向く）
    std::vector<ScreenPointer> pointers;  // 起きた順
    double lookDx = 0.0;  // 見回し（px。右へ動かす = 右を向く）。pointers とは別に足される
    double lookDy = 0.0;  // 見回し（px。下へ動かす = 下を向く）
    double moveX = 0.0;   // 右 +（-1..1）
    double moveZ = 0.0;   // 前 +
    double moveY = 0.0;   // 上 +（fly のシーンだけ）
    bool run = false;
};

// 画面モードの窓（呼び手が用意する）。
struct Screen {
    // いまの窓（Android は ANativeWindow*、Windows は HWND）と大きさ（px）。窓が無い間
    // （Android のバックグラウンド）は null。null の間は描かずに待つ。
    std::function<void*(int& width, int& height)> window;
    // 前回から溜まった入力を返して空にする。
    std::function<ScreenInput()> input;
    // ビューアが入れる: 窓へ描くビューを今すぐ壊す。呼び手は窓を手放す直前に呼ぶ（Android の
    // APP_CMD_TERM_WINDOW。そのコマンドの処理から戻ると窓が消えるので、次のフレームでは遅い）。
    // ビューアのスレッド（= pump の中）から呼ぶこと。窓へ描いていない間は何もしない。
    std::shared_ptr<std::function<void()>> releaseNow = std::make_shared<std::function<void()>>();
};

struct Options {
    std::string scene = "xr_gallery";  // assets/scenes/<名前>.xml
    // 毎フレーム呼ぶ（Android のイベントの処理）。false を返したら終わる。
    std::function<bool()> pump;
    // true = OpenXR を使わず、ヘッドレスの Filament でシーンを読み込んで終わる（HMD の無い
    // PC で、シーン・アセット・マテリアルが読めるかを確かめる）。
    bool check = false;
    // HMD を使わず、模擬した手の姿勢でコントローラの描画を検査する（エンジン版）。
    bool checkControllers = false;
    // モデル拡張だけを無効にして同梱の汎用コントローラを使う。
    bool genericControllers = false;
    // 画面モードの窓。window が空なら画面モードは無い（OpenXR が使えなければ終わる）。
    Screen screen;
    // true = OpenXR を試さずに画面モードで始める。
    bool forceScreen = false;
};

// 終わるまで回す。戻り値はプロセスの終了コード（0 = 正常）。
int run(const Options& options);

}  // namespace wizengine::xrviewer
