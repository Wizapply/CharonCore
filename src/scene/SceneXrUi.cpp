// XR の手のレイで、3D の空間の UI の板（camera / world の Canvas）のボタンを押す
// （Scene のメンバの実装だけ。updateXrHands の先頭から呼ぶ = RENDER スレッド）。
//
// カメラのページのマウス（components/UiPointerInput）と同じ仕事を、手のレイでする:
//   * 指す向きのレイ（aim。無ければ握りの向き）が、HMD で見ているカメラに出ている板に
//     当たったら、その点の上のボタンを hover にする（当たりの規則は scene/UiHit.h = マウスと
//     同じ。板はそのカメラから見た板 = Scene::canvasPlane。手前の板が後ろの板をふさぐ）。
//   * 板を指してトリガーを引いたら押下（pressed）、同じボタンの上で離したらクリックを
//     UiState に積む（PHYSICS が takeClicks で確かめて、ノードの OnUiClick が受ける）。
//   * 板を指して引いたトリガーは UI が取る（captured）= 離すまでテレポートの狙いにしない。
//     板の外で引いたトリガーは今までどおりテレポート（引いたまま板を横切っても押さない）。
// ポインタの枠は手ごと（UiState::handPointerSlot）= ミラーの窓のマウスとも、もう片方の手とも
// 上書きし合わない。物を掴んでいる手は UI を指さない。手前の物に隠れた板にも当たる
// （マウスと同じ。隠れているかの判定は持たない）。
#include "scene/SceneInternal.h"

#include "scene/UiHit.h"
#include "ui/UiPlane.h"

using namespace scene_detail;

namespace {

namespace wxr = wizengine::xr;
namespace ui = wizengine::ui;
using UiState = wizengine::UiState;

// レイで板を指せる遠さ（m。物を掴むレイ SceneXrHands.cpp の kRayLength と同じ）。
constexpr double kUiRayLength = 10.0;

scenemath::Vec3 toEigen(const wxr::Vec3& v) { return scenemath::Vec3(v.x, v.y, v.z); }
wxr::Vec3 toXr(const wizengine::Vec3d& v) { return wxr::Vec3{v.x, v.y, v.z}; }

}  // namespace

void Scene::updateXrUi(std::size_t camera, const wxr::HandInput hands[2], bool simulating,
                       const bool holding[2], XrUiRay out[2]) {
    // 写しは版が変わったときだけ（UI の無いシーンは毎フレーム版を比べるだけ）。
    ui_.copyIfChanged(xrUiKnown_, xrUiSnap_);
    ui_.copyOverridesIfChanged(xrUiOverridesVersion_, xrUiOverrides_);
    // 世代は受け付けるかを見る前に読む（UiPointerInput と同じ。読んだ後に止めた・Reset した
    // 押下は古い世代として捨てられる）。
    const std::uint64_t epoch = editor_.modeEpoch();
    const UiState::Generations generations = ui_.generations();

    for (std::size_t h = 0; h < 2; ++h) {
        const wxr::HandInput& in = hands[h];
        XrUiHand& st = xrUi_[h];
        XrUiRay& ray = out[h];
        ray = XrUiRay{};
        const std::size_t slot = UiState::handPointerSlot(h);
        const bool usable = simulating && in.tracked && !holding[h];
        const bool trigger = usable && in.teleport;
        const bool pressedNow = trigger && !st.wasTrigger;
        const bool releasedNow = !trigger && st.wasTrigger;

        // 手のレイが指す板と、その上のボタン。
        wizengine::uihit::ButtonHit hit;
        if (usable) {
            const wxr::Vec3 aimPos = in.aimTracked ? in.aimPos : in.gripPos;
            const wizengine::vehicle::Quat aimRot = in.aimTracked ? in.aimRot : in.gripRot;
            const wxr::Vec3 aimDir = aimRot.rotate(wxr::Vec3{0.0, 0.0, -1.0});
            ui::CanvasPlane plane;
            const UiPlatePoint p = plateUnderRay(xrUiSnap_, camera, toEigen(aimPos),
                                                 toEigen(aimDir).normalized(), kUiRayLength,
                                                 &plane);
            if (p.canvas >= 0) {
                ray.onPlate = true;
                ray.distance = p.distance;
                ray.point = aimPos + aimDir * p.distance;
                ray.right = toXr(plane.right);
                ray.up = toXr(plane.up);
                const ui::Rect canvas = ui::plateCanvasRect(*xrUiSnap_.liveCanvas(p.canvas));
                wizengine::uihit::buttonOnCanvas(xrUiSnap_, xrUiOverrides_, p.canvas, canvas,
                                                 p.x, p.y, hit);
            }
        }
        const bool onButton = hit.ref.canvas >= 0;
        ray.overButton = onButton;

        // 押した瞬間: 板を指していれば UI が取る（ボタンの上なら押下を始める）。
        if (pressedNow) {
            st.captured = ray.onPlate;
            st.pressing = onButton;
            if (onButton) {
                st.press = hit;
                st.pressOver = true;
                st.pressEpoch = epoch;
                st.pressGenerations = generations;
            }
        }
        // 押した後にモードが変わった・Reset をまたいだ押下は見た目もクリックも出さない。
        const bool live = st.pressing && st.pressEpoch == epoch &&
                          st.pressGenerations.runtime == generations.runtime;
        if (st.pressing && trigger) {
            // 押したボタンの上にいる間だけ押下の見た目（外で離せばクリックにならない）。
            st.pressOver = hit.ref.canvas == st.press.ref.canvas &&
                           hit.ref.element == st.press.ref.element;
            UiState::Pointer pointer;
            pointer.canvas = st.press.ref.canvas;
            if (st.pressOver) pointer = wizengine::uihit::pointerOver(st.press, true);
            if (live) ui_.setPointer(slot, pointer, st.pressGenerations.runtime);
            ray.pressed = live && st.pressOver;
        } else if (st.pressing) {
            // 離した（または手を見失った・物を掴んだ）。ボタンの上でトリガーを離したときだけ
            // クリック（積むのは受け付けるボタンだけ。最後の確かめは UiState::takeClicks）。
            if (live && releasedNow && usable && st.pressOver && st.press.accepts) {
                UiState::PendingClick click;
                click.camera = camera;
                click.ref = st.press.ref;
                click.modeEpoch = st.pressEpoch;
                click.generations = st.pressGenerations;
                ui_.pushClick(click);
            }
            st.pressing = false;
            ui_.setPointer(slot, wizengine::uihit::pointerOver(hit, false), generations.runtime);
        } else {
            // 押していない: 上にいるボタン（無ければ「無し」）。
            ui_.setPointer(slot, wizengine::uihit::pointerOver(hit, false), generations.runtime);
        }
        if (!trigger) st.captured = false;
        ray.captured = st.captured;
        st.wasTrigger = trigger;
    }
}
