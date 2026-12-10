#include "components/UiPointerInput.h"

#include <algorithm>

#include "core/Json.h"
#include "scene/Scene.h"
#include "ui/UiKinds.h"
#include "ui/UiLayout.h"
#include "ui/UiPlane.h"
#include "ui/UiTypes.h"

namespace ui = wizengine::ui;
using UiState = wizengine::UiState;
using wizengine::uihit::pointerOver;

UiPointerInput::UiPointerInput(std::size_t cameraCount) : cams_(cameraCount) {}

UiPointerInput::~UiPointerInput() = default;

bool UiPointerInput::onCommand(Scene& scene, std::size_t camIndex, const std::string& cmd,
                               const nlohmann::json& msg, const UiState::Snapshot& snap,
                               int viewW, int viewH) {
    if (camIndex >= cams_.size()) return false;
    // ノードの上書き（実行時の状態）の写し。変わったときだけ写す（当たりは 1 フレーム古くてよい）。
    scene.ui().copyOverridesIfChanged(overridesVersion_, overrides_);
    Cam& cam = cams_[camIndex];
    const bool dragOrRelease = cmd == "drag" || cmd == "release";
    if (cam.pressing && dragOrRelease) {
        pressCommand(scene, camIndex, cmd, msg, snap, viewW, viewH);
        return true;
    }
    if (cmd == "pick") cam.pressing = false;  // 届かなかった release の残り（押下は捨てる）
    if (cmd != "pick" && cmd != "hover") return false;
    // 世代は受け付けるかを見る前に読む（読んだ後に切り替わっても、古い世代として捨てる）。
    const std::uint64_t epoch = scene.editor().modeEpoch();
    const UiState::Generations generations = scene.ui().generations();
    if (scene.editor().isEditor()) return false;  // エディタ中は選んで編集する物
    return hoverOrPick(scene, camIndex, cmd, msg, snap, viewW, viewH, epoch, generations);
}

UiPointerInput::ButtonHit UiPointerInput::buttonAt(const Scene& scene,
                                                   const UiState::Snapshot& snap,
                                                   std::size_t camIndex, double x, double y,
                                                   int viewW, int viewH) const {
    ButtonHit hit;
    if (viewW <= 0 || viewH <= 0) return hit;  // まだビューが無い
    // このカメラに出ている overlay の Canvas。
    std::vector<int> overlays;
    for (std::size_t i = 0; i < snap.canvases.size(); ++i) {
        const ui::CanvasDesc* desc = snap.liveCanvas(int(i));
        if (desc && ui::overlayShownOnCamera(*desc, int(camIndex))) overlays.push_back(int(i));
    }
    // 1. overlay を手前から（描く順と同じ規則 ui::canvasBehind の逆）。overlay は板より
    //    必ず手前に描かれるので、先に見る。
    std::sort(overlays.begin(), overlays.end(), [&snap](int a, int b) {
        return ui::canvasBehind(snap.liveCanvas(b)->order, b, snap.liveCanvas(a)->order, a);
    });
    for (const int index : overlays) {
        const ui::Rect canvas = ui::canvasRect(snap.liveCanvas(index)->height, viewW, viewH);
        double px = 0.0, py = 0.0;
        ui::ndcToCanvas(canvas, x, y, px, py);
        if (wizengine::uihit::buttonOnCanvas(snap, overrides_, index, canvas, px, py, hit)) {
            return hit;
        }
    }
    // 2. 板（camera / world）。レイの交点は overlay に当たらなかったときだけ求める。
    //    カーソルの下でカメラにいちばん近い板だけを見る（Scene::plateUnderCursor = 手前の板は
    //    そこにボタンが無くても後ろの板をふさぐ）。手前の物に隠れていても当たる（計画の
    //    「今回やらないこと」= 隠れた板の当たりの判定は持たない）。
    const Scene::UiPlatePoint plate = scene.plateUnderCursor(snap, camIndex, x, y);
    if (plate.canvas < 0) return hit;
    const ui::Rect canvas = ui::plateCanvasRect(*snap.liveCanvas(plate.canvas));
    wizengine::uihit::buttonOnCanvas(snap, overrides_, plate.canvas, canvas, plate.x, plate.y,
                                     hit);
    return hit;
}

bool UiPointerInput::hoverOrPick(Scene& scene, std::size_t camIndex, const std::string& cmd,
                                 const nlohmann::json& msg, const UiState::Snapshot& snap,
                                 int viewW, int viewH, std::uint64_t epoch,
                                 const UiState::Generations& generations) {
    const ButtonHit hit = buttonAt(scene, snap, camIndex, wizengine::jsonNumber(msg, "x", 0.0),
                                   wizengine::jsonNumber(msg, "y", 0.0), viewW, viewH);
    const bool pick = cmd == "pick";
    const bool pressed = pick && hit.ref.canvas >= 0;
    scene.ui().setPointer(camIndex, pointerOver(hit, pressed), generations.runtime);
    // hover はほかの係（ギズモのハイライト）にも渡す。ボタンに当たらない pick も流す。
    if (!pressed) return false;
    Cam& cam = cams_[camIndex];
    cam.pressing = true;
    cam.press = hit;
    cam.pressOver = true;
    cam.pressEpoch = epoch;
    cam.pressGenerations = generations;
    // 物の掴みが同じフレームで動かないよう、カーソルを外す（ギズモと同じ）。
    scene.boxController(camIndex).clearPointer();
    return true;
}

void UiPointerInput::pressCommand(Scene& scene, std::size_t camIndex, const std::string& cmd,
                                  const nlohmann::json& msg, const UiState::Snapshot& snap,
                                  int viewW, int viewH) {
    Cam& cam = cams_[camIndex];
    // 押した後にモードが変わった・Reset をまたいだ押下は受け止めるだけ（見た目もクリックも
    // 出さない = Reset で消えた見た目を戻さない）。
    const bool sameMode = cam.pressEpoch == scene.editor().modeEpoch();
    const bool sameRun = cam.pressGenerations.runtime == scene.ui().generations().runtime;
    const bool live = sameMode && sameRun;
    if (cmd == "release") {
        cam.pressing = false;
        if (!live) return;
        // ボタンの上で離したらクリック（release は位置を運ばないので、最後の drag の位置）。
        // 積むのは受け付けるボタンだけ（最後の確かめは takeClicks）。
        if (cam.pressOver && cam.press.accepts) {
            UiState::PendingClick click;
            click.camera = camIndex;
            click.ref = cam.press.ref;
            click.modeEpoch = cam.pressEpoch;
            click.generations = cam.pressGenerations;
            scene.ui().pushClick(click);
        }
        // 世代は押したときの値（live を見た後に止めても、setPointer が古い世代として捨てる）。
        scene.ui().setPointer(camIndex,
                              cam.pressOver ? pointerOver(cam.press, false) : UiState::Pointer{},
                              cam.pressGenerations.runtime);
        return;
    }
    if (!live) return;
    // drag: 押したボタンの上にいる間だけ押下の見た目（外で離せばクリックにならない）。
    const ButtonHit hit = buttonAt(scene, snap, camIndex, wizengine::jsonNumber(msg, "x", 0.0),
                                   wizengine::jsonNumber(msg, "y", 0.0), viewW, viewH);
    cam.pressOver = hit.ref.canvas == cam.press.ref.canvas &&
                    hit.ref.element == cam.press.ref.element;
    UiState::Pointer pointer;
    pointer.canvas = cam.press.ref.canvas;
    if (cam.pressOver) pointer = pointerOver(cam.press, true);
    scene.ui().setPointer(camIndex, pointer, cam.pressGenerations.runtime);
}
