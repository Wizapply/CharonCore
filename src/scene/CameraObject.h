#pragma once

#include <atomic>
#include <cstddef>
#include <mutex>

#include <math/vec3.h>

#include "xr/XrRig.h"

namespace wizengine {
class Renderer;
}

// Unity-style orbit camera as a scene object: it owns its full state (orbit
// angles, distance, pivot target) and every way that state changes (mouse
// orbit/pan/zoom, arrow-key steps). The Scene owns one of these the same way
// it owns the boxes; main just routes input events to it and asks it to apply
// itself to the renderer once per frame.
//
// Threading: mutators are called from the INPUT thread, applyTo() from the
// RENDER thread. Each field is an independent atomic - a torn set of reads
// only ever yields a one-frame-old component, which is harmless for a camera.
class CameraObject {
public:
    // Initial pose and feel. Defined by the scene (Scene.cpp) like every other
    // scene parameter.
    struct Config {
        double azimuth = 0.66;    // radians around Y
        double elevation = 0.34;  // radians above the horizon
        double radius = 12.0;     // metres from the target
        double targetX = 0.0, targetY = 1.0, targetZ = 0.0;

        double minElevation = -0.15;  // don't go under the ground
        double maxElevation = 1.30;   // don't flip over the pole
        // 小物（エンジンの部品など）に寄れるよう 10 cm まで。near クリップは
        // Renderer::setCamera が距離に合わせて縮める（寄っても手前が切れない）。
        double minRadius = 0.1;
        double maxRadius = 60.0;
        // ホイール（dolly）の歩幅の下限を決める距離 (m)。注視点がこれより
        // 近くても 1 刻みはこの距離のときと同じだけ進む（寄るほど鈍くならない）。
        double dollyStepRadius = 1.0;

        double keyStep = 0.08;         // radians per arrow-key press
        double panMetresPerPx = 0.0016;  // at radius 1 (scaled by distance)
    };

    explicit CameraObject(const Config& config);

    // INPUT thread ---------------------------------------------------------
    void stepOrbit(double yawSteps, double pitchSteps);  // arrow keys
    void orbit(double dxRadians, double dyRadians);      // mouse drag
    void pan(double dxPixels, double dyPixels);          // mouse drag (target)
    // ホイール（エディタの組み込みと、シミュレートのイベントの CameraZoom の両方）: 視線の向きへ進む / 下がる。歩幅は距離 × (e^wheelDelta − 1)
    // だが、距離は dollyStepRadius を下限に見る = 近づいても一定の歩幅で進み続ける。
    // 注視点まで minRadius を切るぶんは注視点ごと前へ押す（止まらずに前進する）。
    void dolly(double wheelDelta);

    // ANY thread（エディタのカメラ編集用）------------------------------------
    // オービット状態の読み書き。各フィールドは独立した atomic なので、途中で
    // 別スレッドが読んでも 1 フレーム古い成分が混ざるだけ（カメラには無害）。
    // setPose は elevation / radius を Config の範囲へクランプする。
    double azimuth() const { return azim_.load(); }
    double elevation() const { return elev_.load(); }
    double radius() const { return radius_.load(); }
    void setPose(double azimuthRad, double elevationRad, double radiusMetres);
    void setTarget(double x, double y, double z);
    const Config& config() const { return cfg_; }

    // RENDER thread --------------------------------------------------------
    // Computes eye/target from the current state and sets them on the given
    // renderer view (one view per camera).
    void applyTo(wizengine::Renderer& renderer, std::size_t viewIndex = 0) const;
    // 最後に applyTo へ渡されたビュー番号（最初の applyTo までは -1）。UI の
    // Canvas をどのビューに出すかを、カメラ番号からビュー番号へ引くのに使う
    // （ビューは遅延生成なので、カメラ番号とビュー番号は一致するとは限らない）。
    int viewIndex() const { return viewIndex_.load(std::memory_order_relaxed); }

    // XR カメラなら一人称の目と、見ている先（目から 1 m 先）。
    filament::math::double3 eye() const;
    filament::math::double3 target() const;

    // ---- XR カメラ（一人称のリグ。xr/XrRig.h）------------------------------
    // XR のスロットはオービットの値を使わず、リグ（足元の位置と向き）に頭の姿勢を
    // 足して見る。設計値（文書の値）と実行状態（歩いた後の位置・見回した頭）を
    // 分けて持ち、実行状態は Scene が「やり直し」（開始・停止・Reset）のたびに設計へ
    // 戻す（物が desc の姿勢へ戻るのと同じ原則）。
    // スレッド: 設計値は PHYSICS（Op）・INPUT が書き、入力と頭は INPUT、積分は
    // RENDER（Scene::updateXrRigs）。全部 xrMutex_（末端のロック）の下。
    struct XrDesign {
        wizengine::xr::RigDesc rig;
        double x = 0.0, y = 0.0, z = 0.0;  // 足元（body があればそのローカル）
        double yawDeg = 180.0;             // 0 = +Z を向く（エディタの回転 Y と同じ）
        int body = -1;                     // 載る物（-1 = ワールド）
    };
    // 載っている物の姿勢（RENDER が描画の補間済みの姿勢から渡す）。
    struct XrParent {
        bool valid = false;
        wizengine::xr::Vec3 pos;
        wizengine::vehicle::Quat rot;
    };
    bool isXr() const { return xr_.load(std::memory_order_relaxed); }
    // XR にする / やめる。on なら設計値を入れて実行状態もそこへ戻す。
    // （既定の引数 XrDesign{} はクラスの中では書けない = clang は既定値付きのメンバを持つ
    // 入れ子の型をクラスの定義が終わるまで使わせない。設計値の無い方は別の口にした。）
    void setXr(bool on, const XrDesign& design);
    void setXr(bool on) { setXr(on, XrDesign{}); }
    XrDesign xrDesign() const;
    // 設計値を差し替える。resetRuntime なら実行状態も設計の姿勢へ戻す（位置・向きを
    // 編集したとき）。数値だけ（速さなど）の変更は false = 歩いた位置を保つ。
    void setXrDesign(const XrDesign& design, bool resetRuntime);
    // 実行状態を設計へ戻す（開始・停止・Reset、足場から落ちたとき）。
    void xrResetRuntime();
    // 実行状態（歩いた後の足元・向き・頭）。Inspector の「今の位置を設計にする」用。
    wizengine::xr::RigState xrState() const;
    // INPUT: 頭を回す（マウスで見回す・イベントの CameraRotate）。
    void xrLook(double dYawRad, double dPitchRad);
    // INPUT: 移動の入力（押している間の値）。expiresAt（steady_clock の秒）を過ぎたら
    // 0 に戻す（ブラウザのタブが閉じても歩き続けない）。負 = 次の入力まで保つ。
    void xrSetInput(const wizengine::xr::RigInput& in, double expiresAt);
    // RENDER: 1 フレーム進めて目の位置を決める。world が null なら足場と壁を見ない
    // （物に載っている）。戻り値 = 落ちて設計の位置へ戻した。
    bool xrStep(double now, double dt, const wizengine::xr::World* world,
                const XrParent& parent);
    // ---- OpenXR（XR モード。RENDER）----
    // 足場と壁の当たり判定を使うか（既定 true。文書には保存しない起動の設定）。OpenXR
    // モードで HMD が見るカメラは false = 床・段差・壁を見ずに自由に動く（重力も無い。
    // 高さは設計の足元のまま、fly なら上下できる）。HMD は頭を実際に動かすので、リグだけが
    // 段差を登る・壁で止まると、体の感覚と食い違って酔う・おかしく見える。
    void setXrCollision(bool on) { xrCollide_.store(on, std::memory_order_relaxed); }
    bool xrCollision() const { return xrCollide_.load(std::memory_order_relaxed); }
    // HMD の向きを頭へ（トラッキング空間で測ったヨーとピッチ、ラジアン。位置合わせ
    // （xrRecenter）のヨーを引いてリグからの相対にする。ピッチは ±85° で頭打ち）。
    // 移動の「頭の向き」とミラーの窓の視点がこれに付いていく。
    void xrSetHead(double headYawRad, double headPitchRad);
    // HMD の位置合わせ: トラッキング空間で測った今の頭（位置 x y z、向き x y z w）の真下が
    // リグの足元に、頭の向き（水平）がリグの前に来るように空間をずらす（xrStage が掛ける）。
    // STAGE 空間の原点はプレイエリアの中心なので、合わせないと座った場所が中心から
    // 離れているぶん視点がずれる。高さは触らない（実際の頭の高さのまま）。実行状態でも
    // 設計値でもない = Reset・シーンの切り替えでは消えず、次に合わせるまで保つ。
    void xrRecenter(const double headPos[3], const double headRot[4]);
    // OpenXR のトラッキング空間（STAGE / LOCAL）をワールドのどこに置くか。原点 = 足元
    // （floorLevel = false のときは目の高さを足す = LOCAL は原点が目の高さ）、向き = 空間の
    // -Z がリグの前。載っている物があればその姿勢も掛ける。
    struct XrStage {
        wizengine::xr::Vec3 pos;
        wizengine::vehicle::Quat rot;
    };
    XrStage xrStage(bool floorLevel) const;
    // テレポート（Phase 3）: 頭 headWorld の真下が feetWorld に来るようにリグの足元を
    // 置き直す（ルームスケールで足元から離れて立っていても、着地点の上に頭が来る）。
    // 物に載っている間は何もしない（false）。実行状態だけを変える = Reset で設計へ戻る。
    bool xrTeleport(const wizengine::xr::Vec3& feetWorld, const wizengine::xr::Vec3& headWorld);

private:
    void addElevation(double delta);
    // xrMutex_ を持って呼ぶ。実行状態から目と注視点を作り直す。
    void xrUpdateViewLocked(const XrParent& parent);
    void xrResetLocked();

    Config cfg_;
    std::atomic<double> azim_;
    std::atomic<double> elev_;
    std::atomic<double> radius_;
    // 引ける距離の上限。最初は cfg_.maxRadius で、setPose が上限より遠い距離を
    // 受けたら（シーン文書の <camera radius> で広い場面を映すとき）その距離まで上げる。
    // ホイールで寄った後に同じ所まで引き戻せるように、下げはしない。
    std::atomic<double> maxRadius_;
    std::atomic<double> tx_, ty_, tz_;
    // applyTo（const）が書く。書くのも読むのも RENDER スレッドだが、ほかの
    // フィールドと同じく atomic にしておく（別のスレッドが読んでも壊れない）。
    mutable std::atomic<int> viewIndex_{-1};

    // XR（xrMutex_ の下。xr_ だけは atomic = 毎回ロックせずに種類を見られる）。
    std::atomic<bool> xr_{false};
    std::atomic<bool> xrCollide_{true};
    mutable std::mutex xrMutex_;
    XrDesign xrDesign_;
    wizengine::xr::RigState xrState_;
    wizengine::xr::RigInput xrInput_;
    double xrInputExpires_ = -1.0;
    XrParent xrLastParent_;
    // xrRecenter の値（トラッキング空間の頭の水平位置とヨー。既定 = ずらさない）。
    double xrCalibX_ = 0.0, xrCalibZ_ = 0.0, xrCalibYaw_ = 0.0;
    filament::math::double3 xrEye_{0.0, 1.6, 0.0};
    filament::math::double3 xrTarget_{0.0, 1.6, -1.0};
};
