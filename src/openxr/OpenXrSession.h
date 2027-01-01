#pragma once
// OpenXR モード（server.mode = "xr"）の係。HMD（OpenXR のランタイム = SteamVR・
// Oculus・WMR・Monado …）へ、XR カメラの目で描いた絵を出す。
//
// 流れ（main.cpp の xr モード）:
//   1. createInstance()        … OpenXR のインスタンスと HMD（system）を探す。
//                                 ランタイムが無い・HMD がつながっていないときはここで失敗。
//   2. platform() を Renderer へ … Filament の Vulkan の VkInstance / VkPhysicalDevice /
//                                 VkDevice を OpenXR（XR_KHR_vulkan_enable2）に作らせる =
//                                 HMD がつながった GPU で、ランタイムと同じデバイスを使う。
//   3. start()                  … Engine ができた後に、セッション・空間・目ごとの
//                                 スワップチェーン・コントローラの操作を作る。
//   4. 毎フレーム beginFrame()  … イベントを見て、走っていれば xrWaitFrame（HMD の
//                                 リフレッシュに合わせて待つ）・xrBeginFrame・目の姿勢。
//      目ごとに Renderer::renderXrEye（Filament の SwapChain = OpenXR のスワップ
//      チェーン。取得と返却は Filament の driver スレッドが platform の acquire /
//      present で行う）→ Renderer::finishXrFrame（GPU まで待つ）→ endFrame()。
//
// OpenXR・Vulkan・Filament の型はこのヘッダに出さない（main.cpp が OpenXR の
// ヘッダを要らないように）。実装は OpenXrSession.cpp（WIZ_HAVE_OPENXR のビルドだけ。
// 無いビルドは createInstance が理由を返して失敗する）。
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/PadState.h"

namespace filament::backend {
class Platform;
}

namespace wizengine::openxr {

// 目 1 つぶんの姿勢と視野（OpenXR の参照空間 = ステージ。右手系・+Y 上・-Z 前 =
// Filament のカメラと同じ向きの約束）。
struct EyeView {
    double pos[3] = {0, 0, 0};
    double rot[4] = {0, 0, 0, 1};  // 四元数 x y z w
    // 視野の角度（ラジアン。左と下は負）。
    double angleLeft = -0.8, angleRight = 0.8, angleUp = 0.8, angleDown = -0.8;
};

// Steam Frame のモデルを動かすためだけのボタン。リグの操作や物理判定には渡さない。
struct FrameButtons {
    bool a = false, b = false, x = false, y = false;
    bool up = false, down = false, left = false, right = false;
    bool view = false, menu = false, leftBumper = false, rightBumper = false, rightStick = false;
};

// コントローラの移動の入力（リグの RigInput と同じ向き: 右 + / 前 + / 上 + / 右回り +）。
struct ControllerInput {
    bool active = false;  // 触っている（スティックを遊びより倒している・走るを押している）
    double moveX = 0.0, moveZ = 0.0, moveY = 0.0, turn = 0.0;
    bool run = false;
    FrameButtons buttons;
};

// 手（コントローラ）1 本の姿勢とボタン（Phase 3 の掴みとテレポート）。姿勢は目と同じ
// 参照空間（ステージ）。grip = 握った手の中心（-Z = 握った拳の前、OpenXR の grip pose）、
// aim = 指す向き（-Z がレイ。OpenXR の aim pose）。
struct HandPose {
    bool tracked = false;     // 握りの姿勢が分かる（トラッキングしている）
    double gripPos[3] = {0, 0, 0};
    double gripRot[4] = {0, 0, 0, 1};  // 四元数 x y z w
    bool aimTracked = false;
    double aimPos[3] = {0, 0, 0};
    double aimRot[4] = {0, 0, 0, 1};
    bool hasVelocity = false;  // 握りの速度と角速度（空間の座標、m/s・rad/s）
    double vel[3] = {0, 0, 0};
    double angVel[3] = {0, 0, 0};
    bool grab = false;      // 握りボタン（squeeze）= 掴む
    bool teleport = false;  // トリガー = テレポートの狙い（離したら跳ぶ）
    // イベント（onHand）へ渡すボタンとスティック（名前は pad::handButtons / handAxes）。
    pad::State input;
    // Steam Frame の描画専用の押し込み量（0..1）。上の操作判定はクリックのまま。
    float triggerValue = 0, squeezeValue = 0;
};

// コントローラの見た目（デバイス本物の 3D モデル）。ランタイムが拡張で渡す glTF（GLB）を
// そのまま使う。拡張は XR_EXT_interaction_render_model（Khronos 共通）> XR_FB_render_model
// （Meta）> XR_MSFT_controller_model（WMR）の順で、ランタイムが持つ最初の 1 つ
// （OpenXrRenderModels.cpp）。どれも無ければ key が空のまま（呼び手が汎用モデルを描く）。
struct ControllerModelNode {
    bool visible = true;
    double pos[3] = {0, 0, 0};
    double rot[4] = {0, 0, 0, 1};  // 四元数 x y z w（親のノードの座標 = glTF のノードの local）
};
struct ControllerModel {
    // GLB を見分ける鍵（変わったら読み直す。空 = この手のモデルは無い）と中身。
    std::string key;
    std::shared_ptr<const std::vector<std::uint8_t>> glb;
    const char* source = "";  // "EXT" / "FB" / "MSFT"（ログ用）
    // Steam Frame 版の EXT モデルでは、部品の追跡が途切れても本体を隠さない。
    bool steamFrame = false;
    // 動くノード（ボタン・トリガー・スティック）の glTF のノード名（MSFT は親の名前も
    // 合わせて引く。空 = 名前だけ）と、その今の姿勢（nodeNames と同じ並び）。
    std::vector<std::string> nodeNames;
    std::vector<std::string> nodeParents;
    std::vector<ControllerModelNode> nodes;
    // このフレームに描くか（追えている）と、glTF のルートの姿勢（参照空間 = 目と同じ）。
    bool visible = false;
    double pos[3] = {0, 0, 0};
    double rot[4] = {0, 0, 0, 1};  // 四元数 x y z w
};

class Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Android（Quest / Pico のスタンドアロン）: OpenXR のローダーとインスタンスに渡す
    // JavaVM* と Activity の jobject（ANativeActivity の vm / clazz）。createInstance の前に
    // 1 回呼ぶ。Android 以外では何もしない。
    static void setAndroidContext(void* javaVm, void* activityObject);

    // インスタンスと HMD。失敗したら false と英語の理由（ログに出す）。
    bool createInstance(std::string& error, bool useRuntimeModels = true);
    // Filament の Engine に渡す Vulkan の platform（createInstance の後）。Session が持つ
    // = Engine より長く生きる（main は Session を Renderer より先に作る）。
    filament::backend::Platform* platform();
    // ランタイムと HMD の名前（ログ用）。
    std::string runtimeName() const;
    std::string systemName() const;

    // Engine ができた後: セッション・参照空間・スワップチェーン・操作。
    bool start(std::string& error);

    // 目の数（ステレオ = 2）と、目ごとの絵の大きさ（ランタイムの推奨）。
    int eyeCount() const;
    int eyeWidth() const;
    int eyeHeight() const;
    // その目の Filament の SwapChain を作るときの nativeWindow（platform が見分ける印）。
    void* eyeSwapChainToken(int eye) const;

    enum class Frame {
        Idle,    // セッションが走っていない（待つ）: 描かずに少し寝る
        Skip,    // 走っているが描かなくてよい（HMD を外した等）: endFrame(false) だけ
        Render,  // 描く: 目の姿勢が views に入る
        Quit,    // ランタイムが終わった・セッションが失われた
    };
    // 目の姿勢は参照空間（floorLevel = true なら床が y = 0、false なら起動時の頭の
    // 位置が原点 = 呼び手が目の高さを足す）。
    Frame beginFrame(EyeView views[2], bool& floorLevel);
    // xrEndFrame（rendered = 目の絵をそろって描けた = 投影レイヤを出す）。
    void endFrame(bool rendered);

    // コントローラ（beginFrame で同期した値）。
    ControllerInput controllers() const;
    // 左右の手（0 = 左、1 = 右。beginFrame で HMD の表示時刻に合わせて測った値）。
    void hands(HandPose out[2]) const;
    // 左右のコントローラのモデル（beginFrame で手と同じ表示時刻に合わせて測った値）。
    void controllerModels(ControllerModel out[2]) const;

    // 目のスワップチェーンと深度の画像を返し、セッションを閉じる。Renderer::releaseXrEyes（Filament の
    // SwapChain を壊して GPU を待つ）の後、Renderer（= Engine と Vulkan のデバイス）を
    // 壊す前に呼ぶ。
    void releaseEyes();
    // セッションを終える（main の終わり。Engine を壊した後でもよい）。
    void shutdown();

    // 中身（OpenXrSession.cpp だけが知る。platform の実装からも触るので公開の名前）。
    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace wizengine::openxr
