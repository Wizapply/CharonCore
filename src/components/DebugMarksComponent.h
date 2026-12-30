#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <vector>

#include <math/vec3.h>

#include "physics/PhysicsTypes.h"
#include "scene/SceneComponent.h"

namespace wizengine {
struct BatchShape;
}

// 物理の目印（World タブの「表示」 = editor::ViewMarks の centers / contacts / colliders）。
//   重心          … 動くオブジェクトの重心の十字
//   接触点と力    … 接触点ごとの印と、動く側の物が受けている力の向きの線
//   当たり判定の枠 … Chrono の衝突モデルに入っている形の輪郭
// 計算には関わらない。エディタ専用レイヤに描くので、映るのはエディタカメラだけ。
//
// ---- スレッド ---------------------------------------------------------------
//   onPhysicsPassEnd / onEditorStep / onPhysicsPaused : PHYSICS … 目印の元（姿勢・線分・
//       接触）を 1 フレームにまとめて公開する。全部消えていれば何もしない
//   onRender : RENDER … 前回と今回のフレームの間を、物と同じ割合（Scene::renderAlpha）で
//       補間して線にする
// スレッドをまたぐのは prev_ / cur_ だけ（mutex_ は末端のロック。中身は公開後に変えない）。
class DebugMarksComponent : public SceneComponent {
public:
    void onPhysicsPassEnd(Scene& scene) override { publish(scene, true); }
    void onEditorStep(Scene& scene, double dt) override {
        (void)dt;
        publish(scene, false);
    }
    void onPhysicsPaused(Scene& scene) override { publish(scene, false); }
    void onObjectsCleared(Scene& scene) override;
    void onRender(Scene& scene) override;

private:
    struct Center {
        std::size_t object = 0;
        double x = 0.0, y = 0.0, z = 0.0;
    };
    struct Contact {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        float fx = 0.0f, fy = 0.0f, fz = 0.0f;  // 動く側の物が受ける力 (N)
    };
    struct Frame {
        std::vector<Center> centers;
        std::vector<Contact> contacts;
        std::vector<ColliderBody> colliders;
    };
    using FramePtr = std::shared_ptr<const Frame>;

    // moving = シミュレートのパスの終わり（前回との間を補間する）。
    void publish(Scene& scene, bool moving);

    std::mutex mutex_;
    FramePtr prev_, cur_;

    // RENDER スレッドだけが使う。
    bool made_ = false;           // 線の入れ物を作った（最初に要るときに作る）
    bool shown_ = false;          // 前のフレームで何か送った
    std::size_t centerBatch_ = 0;
    std::size_t contactBatch_ = 0;
    std::size_t movingSet_ = 0;   // 動く物の枠
    std::size_t fixedSet_ = 0;    // 固定の物の枠（変わったときだけ送る）
    std::vector<ColliderBody> fixedSent_;
    std::vector<filament::math::float3> points_;
};
