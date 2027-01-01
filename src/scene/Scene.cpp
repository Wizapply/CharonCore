// Scene の中核: 構築・物理ステップ・組み込みコンポーネント（カメラ操作と
// マウス操作）・ジョイントの張り直し・描画スレッドへの反映。
// エディタ操作は SceneEdit.cpp、イベントの実行は SceneEvents.cpp、
// 文書との変換は SceneSerialize.cpp。共通の下準備は SceneInternal.h。
#include "scene/SceneInternal.h"
#include "scene/PrefabDefaults.h"
#include "physics/PluginWorld.h"
#include "components/UiInputComponent.h"
#include "components/UiRenderComponent.h"

#include <map>


using namespace chrono;
using namespace scene_detail;

namespace {

// ステータスに出すシーンの名前（無題はブラウザの見出しと同じ表記）。
std::string sceneLabel(const std::string& sceneFile) {
    return sceneFile.empty() ? std::string("(無題のシーン)") : sceneFile;
}

// ページのカメラ操作。ブラウザと Window の窓はマウスの生の入力（`mouse`）を送るだけで、
// それを何に使うかはモードとカメラで決まる（routeInput）:
//   * エディタ … どのカメラも組み込みの操作（左ドラッグ = 回す、右 / 中 = 平行移動、
//     ホイール = 寄る）。配置作業の道具なので、シーンのスクリプトに左右させない。
//   * シミュレートのエディタカメラ … 同じ組み込みの操作（イベントは通さない）。
//   * シミュレートの他のカメラ … シーンのイベントアセットの OnMouseDrag / OnWheel へ流す
//     （Scene::runInputEvents）。**付いていなければ動かない** = シーンの作者が決めた画角の
//     まま。動かしたいシーンは共通イベント camera_control を付ける。
//   * エディタの無い起動（Window / XR モード）… 付いていればイベント、受けるトリガーが
//     無ければ組み込みの操作（エディタカメラが無いので、窓が見回せなくなるのを防ぐ）。
// 矢印キー（`camera`）はどちらのモードでも組み込み。
//
// /input は誰でも叩けるので、どのコマンドも型を信じない（jsonNumber / jsonInt /
// jsonBool / jsonString。nlohmann の value() は型違いで投げる）。
class CameraControlComponent : public SceneComponent {
public:
    // 1 回ぶんの移動量の上限 (px)。壊れた値・巨大な値でカメラが吹き飛ばない。
    static constexpr double kMaxInputPx = 1.0e5;
    // 矢印キーの 1 コマンドの刻みの数の上限。
    static constexpr double kMaxKeySteps = 1.0e3;

    bool onCommand(Scene& scene, std::size_t cam,
                   const nlohmann::json& msg) override {
        namespace ed = wizengine::editor;
        const std::string cmd = ed::jsonString(msg, "cmd", "");
        if (cmd == "camera") {  // arrow keys: fixed-size orbit steps
            scene.camera(cam).stepOrbit(
                std::clamp(ed::jsonNumber(msg, "yaw", 0.0), -kMaxKeySteps, kMaxKeySteps),
                std::clamp(ed::jsonNumber(msg, "pitch", 0.0), -kMaxKeySteps, kMaxKeySteps));
        } else if (cmd == "mouse") {
            Scene::InputEvent ev;
            ev.wheel = ed::jsonString(msg, "type", "") == "wheel";
            ev.button = ev.wheel ? -1 : ed::jsonInt(msg, "button", 0);
            ev.ctrl = ed::jsonBool(msg, "ctrl", false);
            ev.shift = ed::jsonBool(msg, "shift", false);
            ev.alt = ed::jsonBool(msg, "alt", false);
            ev.dx = ed::jsonNumber(msg, "dx", 0.0);
            ev.dy = ed::jsonNumber(msg, "dy", 0.0);
            routeInput(scene, cam, ev);
        } else if (cmd == "xr.move") {
            // XR カメラの移動の入力（押している間の値、-1..1）。そのページのカメラが
            // XR のときだけ効く。ttl（秒）を付けた入力はその時間で 0 に戻る（ブラウザは
            // 押している間 250 ms ごとに送り直す = タブが閉じても歩き続けない）。
            // 運転（drive）と同じく、どのモード・どのカメラのページからでも受ける。
            CameraObject& c = scene.camera(cam);
            if (!c.isXr()) return true;
            namespace ed = wizengine::editor;
            wizengine::xr::RigInput in;
            in.moveX = ed::jsonNumber(msg, "x", 0.0);
            in.moveZ = ed::jsonNumber(msg, "z", 0.0);
            in.moveY = ed::jsonNumber(msg, "y", 0.0);
            in.turn = ed::jsonNumber(msg, "turn", 0.0);
            in.run = ed::jsonBool(msg, "run", false);
            const double ttl = ed::jsonNumber(msg, "ttl", -1.0);
            const double now = wizengine::steadyNowSeconds();
            c.xrSetInput(in, (std::isfinite(ttl) && ttl > 0.0) ? now + std::min(ttl, 5.0) : -1.0);
        } else if (cmd == "pick") {
            BoxController& ctl = scene.boxController(cam);
            const std::size_t prev = ctl.selected();
            const std::size_t hit = scene.pickBoxAt(ed::jsonNumber(msg, "x", 0.0),
                                                    ed::jsonNumber(msg, "y", 0.0), cam);
            // エディタ（エディタカメラ）では、まだ選んでいなかった物を押したら
            // 選ぶだけにして、そのドラッグでは動かさない。既に選んでいる物を
            // 押したときだけ掴んで移動する（クリックした瞬間に物がずれない）。
            // シミュレート中と他のカメラは従来どおり押した物をそのまま掴む。
            ctl.setDragLocked(scene.editsFrom(cam) && hit != BoxController::kNone &&
                              hit != prev);
            LOGD("scene", "pick (camera %zu): %s", cam,
                 hit == BoxController::kNone
                     ? "(none)"
                     : ("object " + std::to_string(hit)).c_str());
        } else {
            return false;
        }
        return true;
    }

    // カメラのドラッグ / ホイールの 1 回ぶんを、そのカメラとモードに合う先へ流す（唯一の
    // 定義。マウスの `mouse` と、何も掴まなかったタッチの 1 本指 = BoxControlComponent が
    // 同じここを通る）。量は上限へ丸める。
    static void routeInput(Scene& scene, std::size_t cam, Scene::InputEvent ev) {
        namespace ed = wizengine::editor;
        ev.dx = std::isfinite(ev.dx) ? std::clamp(ev.dx, -kMaxInputPx, kMaxInputPx) : 0.0;
        ev.dy = std::isfinite(ev.dy) ? std::clamp(ev.dy, -kMaxInputPx, kMaxInputPx) : 0.0;
        if (scene.camera(cam).isXr()) {
            // XR カメラは組み込み（どのモードでも）: ドラッグ = 見回す（右へ = 右を
            // 向く、下へ = 下を見る。オービットと同じ手触りの量）。ホイールは使わない。
            if (!ev.wheel) {
                scene.camera(cam).xrLook(-ev.dx * ed::kInputRotateRadPerPx,
                                         -ev.dy * ed::kInputRotateRadPerPx);
            }
        } else if (scene.mode() == ed::AppMode::Editor ||
                   (scene.editorEnabled() && cam == scene.editorCamera())) {
            applyBuiltin(scene.camera(cam), ev);
        } else if (!scene.runInputEvents(cam, ev) && !scene.editorEnabled()) {
            applyBuiltin(scene.camera(cam), ev);
        }
    }

    // 組み込みの操作。量の換算はイベントのカメラのアクションと同じ値
    // （エディタとシミュレートで手触りを揃える）。
    static void applyBuiltin(CameraObject& c, const Scene::InputEvent& ev) {
        namespace ed = wizengine::editor;
        if (ev.wheel) {
            // 寄るほど鈍くならないよう、倍率のズームではなく前進（dolly）にする。
            c.dolly(ev.dy / Scene::kWheelPxPerNotch * ed::kInputZoomPerNotch);
        } else if (ev.button == 0) {
            c.orbit(-ev.dx * ed::kInputRotateRadPerPx, ev.dy * ed::kInputRotateRadPerPx);
        } else if (ev.button == 1 || ev.button == 2) {
            c.pan(ev.dx, ev.dy);
        }
    }
};

// ブラウザのドラッグ（掴む・引く・離す）を受け、エディタモードでは掴んだ物を
// 置き直し、カメラごとの色分けハイライトを保つ。
//
// **シミュレート中に掴んだ物を引き寄せるのは、ここではなくイベントアセット**
// （onGrab → grabPull）。エンジンに「掴んだら動く」は焼き込まない、という
// 整理で、既定シーンに付いている "pickup" スクリプトがその配線を持つ。
// 掴みの計算そのもの（対象・カーソルの指す点・引っぱり線）は Scene が持つ
// （Scene::pointerGrab）: エディタの置き直しとイベントの引き寄せで同じ答えが
// 要るため。
class BoxControlComponent : public SceneComponent {
public:
    // エディタモードでのドラッグ: 力で引っぱるのではなく、置いた場所そのものを
    // 書き換える。掴んだ物がカーソルに正確に付いてくるので、配置作業がしやすい。
    // 置き直せるのはエディタカメラだけ - 他のカメラは見る・選ぶまで。
    void onEditorStep(Scene& scene, double dt) override {
        (void)dt;
        const std::size_t editorCam = scene.editorCamera();
        scene.clearGrabLines();  // エディタでは物がカーソル上にあるので線は出さない
        Scene::PointerGrab g;
        if (!scene.pointerGrab(editorCam, g) || !g.valid) {
            editorDrag_.active = false;
            return;
        }
        // 掴んだ瞬間の「物の中心 − カーソルの指す点」を覚えて保つ。中心を
        // カーソルへ合わせると、端を押しただけで中心が押した点へ飛んでしまう。
        if (!editorDrag_.active || editorDrag_.index != g.index) {
            editorDrag_.active = true;
            editorDrag_.index = g.index;
            editorDrag_.ox = g.objX - g.tgtX;
            editorDrag_.oy = g.objY - g.tgtY;
            editorDrag_.oz = g.objZ - g.tgtZ;
        }
        scene.moveObject(g.index, g.tgtX + editorDrag_.ox, g.tgtY + editorDrag_.oy,
                         g.tgtZ + editorDrag_.oz);
    }

    bool onCommand(Scene& scene, std::size_t cam,
                   const nlohmann::json& msg) override {
        namespace ed = wizengine::editor;
        const std::string cmd = ed::jsonString(msg, "cmd", "");
        if (cmd == "drag") {
            const double x = ed::jsonNumber(msg, "x", 0.0);
            const double y = ed::jsonNumber(msg, "y", 0.0);
            BoxController& ctl = scene.boxController(cam);
            if (ctl.selected() != BoxController::kNone) {
                // holding something: pull it（選んだだけの押下は離すまで動かさない）
                if (!ctl.dragLocked()) {
                    const bool touch = ed::jsonBool(msg, "touch", false);
                    ctl.setPointer(x, y, touch);
                    scene.pushPointerTouch(cam, true, x, y, touch);  // 触れたトリガー（OnTouch）
                }
            } else if (ed::jsonBool(msg, "touch", false) &&
                       lastPointer_.size() > cam && lastPointer_[cam].valid) {
                // Touch only: a finger that grabbed nothing orbits instead.
                // The client cannot know whether the press hit an object
                // without waiting for a round trip, which would swallow the
                // start of the gesture, so the decision is made here.
                // With a mouse there is no such problem - Ctrl+drag is the
                // camera and a plain drag that hits nothing does nothing.
                // 移動量は px に直して左ドラッグと同じ入力として扱う。流し先（組み込みか
                // イベントか・XR カメラの見回し）と量の上限はマウスと同じ 1 か所。
                Scene::InputEvent ev;
                ev.button = 0;
                ev.dx = (x - lastPointer_[cam].x) * kTouchPxPerNdc;
                ev.dy = -(y - lastPointer_[cam].y) * kTouchPxPerNdc;
                CameraControlComponent::routeInput(scene, cam, ev);
            }
            if (lastPointer_.size() <= cam) lastPointer_.resize(cam + 1);
            lastPointer_[cam] = {true, x, y};
            return true;
        }
        if (cmd == "release") {
            // エディタでは（エディタカメラに限り）掴んだままにしておく。離した
            // 瞬間に選択が外れると、置いた直後にインスペクタで数値を詰める、
            // という流れができない。シミュレート中と他のカメラは今までどおり。
            const bool keepSelection =
                scene.mode() == wizengine::editor::AppMode::Editor &&
                cam == scene.editorCamera();
            if (!keepSelection) {
                scene.boxController(cam).setSelected(BoxController::kNone);
            }
            scene.boxController(cam).clearPointer();
            scene.pushPointerTouch(cam, false, 0.0, 0.0, false);
            scene.boxController(cam).setDragLocked(false);
            if (lastPointer_.size() > cam) lastPointer_[cam].valid = false;
            return true;
        }
        if (cmd == "select") {  // clicked in the sidebar hierarchy
            const int idx = ed::jsonInt(msg, "index", -1);
            // INPUT スレッドからオブジェクト一覧を見るのでロックする。
            auto lk = scene.lockObjects();
            const bool ok = idx >= 0 && std::size_t(idx) < scene.objectCount() &&
                            scene.objectAlive(std::size_t(idx));
            scene.boxController(cam).setSelected(ok ? std::size_t(idx)
                                                    : BoxController::kNone);
            // オブジェクトを選んだら、ライト / カメラのエディタ選択は外す
            // （両方が同時に立つとギズモの対象が曖昧になる）。
            if (cam == scene.editorCamera()) scene.editor().clearSel();
            return true;
        }
        return false;
    }

    void onRender(Scene& scene) override {
        // Grab lines are real geometry in the scene, so they follow the object
        // in 3D and are visible from every camera. 端点を書くのは物理スレッド
        // （grabPull アクション）で、ここは読んでレンダラへ流すだけ。
        for (std::size_t c = 0; c < scene.cameraCount(); ++c) {
            double a[3] = {0.0, 0.0, 0.0};
            double b[3] = {0.0, 0.0, 0.0};
            const bool on = scene.grabLine(c, a, b);
            scene.renderer().setGrabLine(
                c, {float(a[0]), float(a[1]), float(a[2])},
                {float(b[0]), float(b[1]), float(b[2])}, on);
        }

        // Selections are per camera, so several highlights can be lit at once;
        // the renderer is only touched when a selection changes.
        if (last_.size() != scene.cameraCount()) {
            last_.assign(scene.cameraCount(), BoxController::kNone);
        }
        for (std::size_t c = 0; c < scene.cameraCount(); ++c) {
            const std::size_t sel = scene.boxController(c).selected();
            if (sel == last_[c]) continue;
            setMark(scene, last_[c], c, false);
            setMark(scene, sel, c, true);
            last_[c] = sel;
        }
    }

private:
    static void setMark(Scene& scene, std::size_t index, std::size_t cam,
                        bool on) {
        if (index >= scene.objectCount()) return;
        const GameObject& obj = scene.object(index);
        if (obj.renderId == GameObject::kInvalidId) return;
        // 描き方はオブジェクトごと: 箱・球は組み込みメッシュ、mesh 指定の
        // 物は glTF の実体（<asset> の <mesh> をシーン文書が割り当てる）。
        if (obj.modelDraw) {
            scene.renderer().setModelInstanceTint(
                obj.renderId, scene.cameraColor(cam),
                on ? scene.selectedWhiten() : 0.0f);
        } else {
            scene.renderer().setBoxHighlighted(obj.renderId, on ? int(cam) : -1);
        }
    }

    std::vector<std::size_t> last_;  // render thread only

    // エディタの置き直しの掴み（PHYSICS スレッドの onEditorStep だけが触る）。
    struct EditorDrag {
        bool active = false;
        std::size_t index = BoxController::kNone;
        double ox = 0.0, oy = 0.0, oz = 0.0;  // 物の中心 − カーソルの指す点
    };
    EditorDrag editorDrag_;

    // Previous pointer position per camera (input thread), so a drag that
    // grabbed nothing can be turned into an orbit.
    struct LastPointer {
        bool valid = false;
        double x = 0.0, y = 0.0;
    };
    std::vector<LastPointer> lastPointer_;
    // タッチの 1 本指の移動量（正規化座標）→ px。画面は 2 単位なので、半画面のドラッグで
    // 1.6 rad 回る（1.6 / 0.005 = 320 px / 単位。以前の kOrbitRadPerNdc = 1.6 と同じ手触り）。
    static constexpr double kTouchPxPerNdc = 320.0;
};

}  // namespace

float Scene::selectedWhiten() const {
    return kSelectedWhiten;
}

filament::math::float3 Scene::cameraColor(std::size_t cameraIndex) const {
    const auto& colors = cameraColors();
    return colors[cameraIndex % colors.size()];
}

void Scene::addComponent(std::unique_ptr<SceneComponent> component) {
    components_.push_back(std::move(component));
}

bool Scene::dispatchCommand(std::size_t camIndex, const nlohmann::json& msg) {
    for (auto& c : components_) {
        if (c->onCommand(*this, camIndex, msg)) return true;
    }
    return false;
}

void Scene::postCommand(std::size_t camIndex, nlohmann::json msg) {
    std::lock_guard<std::mutex> lk(postMutex_);
    // 取り出されないまま溜まらないように（INPUT は 4 ms ごとに取り出す）。
    if (postedCommands_.size() >= 256) postedCommands_.erase(postedCommands_.begin());
    postedCommands_.emplace_back(camIndex, std::move(msg));
}

std::vector<std::pair<std::size_t, nlohmann::json>> Scene::takePostedCommands() {
    std::lock_guard<std::mutex> lk(postMutex_);
    std::vector<std::pair<std::size_t, nlohmann::json>> out;
    out.swap(postedCommands_);
    return out;
}

bool Scene::postMessage(const std::string& name) {
    if (name.empty() || editor_.isEditor()) return false;
    std::lock_guard<std::mutex> lk(postMutex_);
    if (postedMessages_.size() >= 64) postedMessages_.erase(postedMessages_.begin());
    postedMessages_.push_back({name, editor_.modeEpoch()});
    return true;
}

bool Scene::postKey(const std::string& name, std::size_t camera, KeyAction action) {
    if (name.empty() || editor_.isEditor()) return false;
    std::lock_guard<std::mutex> lk(postMutex_);
    const auto epoch = editor_.modeEpoch();
    if (heldKeysEpoch_ != epoch) {
        heldKeys_.clear();
        heldKeysEpoch_ = epoch;
    }
    if (action != KeyAction::Tap) {
        const auto id = std::make_pair(camera, name);
        if (action == KeyAction::Up) {
            heldKeys_.erase(id);
            return true;
        }
        // 切断して離した通知が来ない場合にも止める。Reset 後に更新だけで再発進させない。
        const auto now = std::chrono::steady_clock::now();
        const auto until = now + std::chrono::milliseconds(800);
        auto it = heldKeys_.find(id);
        if (action == KeyAction::Refresh) {
            if (it != heldKeys_.end() && it->second > now) it->second = until;
            return true;
        }
        if (it != heldKeys_.end() && it->second > now) return true;
        if (heldKeys_.size() >= 64) return false;
        heldKeys_[id] = until;
    }
    if (postedKeys_.size() >= 64) postedKeys_.erase(postedKeys_.begin());
    postedKeys_.push_back({name, epoch});
    return true;
}

void Scene::requestTableDialog(const std::string& table) {
    std::lock_guard<std::mutex> lk(postMutex_);
    tableDialogRequest_ = table;
}

bool Scene::takeTableDialogRequest(std::string& table) {
    std::lock_guard<std::mutex> lk(postMutex_);
    if (tableDialogRequest_.empty()) return false;
    table.swap(tableDialogRequest_);
    tableDialogRequest_.clear();
    return true;
}

std::vector<std::string> Scene::takeKeyPresses(std::set<std::string>& held) {
    std::vector<PostedMessage> taken;
    const std::uint64_t epoch = editor_.modeEpoch();
    held.clear();
    {
        std::lock_guard<std::mutex> lk(postMutex_);
        taken.swap(postedKeys_);
        if (heldKeysEpoch_ != epoch) heldKeys_.clear();
        if (!heldKeys_.empty()) {
            const auto now = std::chrono::steady_clock::now();
            for (auto it = heldKeys_.begin(); it != heldKeys_.end();) {
                if (it->second <= now) it = heldKeys_.erase(it);
                else {
                    held.insert(it->first.second);
                    ++it;
                }
            }
        }
    }
    std::vector<std::string> out;
    for (auto& k : taken) {
        if (k.modeEpoch == epoch) out.push_back(std::move(k.name));
    }
    return out;
}

Scene::Scene(PhysicsWorld& physics, wizengine::Renderer& renderer,
             SceneSystemConfig sys)
    : physics_(physics),
      renderer_(renderer),
      terrainLibrary_(std::make_unique<wizengine::terrain::TerrainLibrary>(
          std::filesystem::u8path(wizengine::assetPath("terrains")))),
      terrainUndo_(std::make_unique<wizengine::terrain::TerrainUndoStack>()) {
    sys_ = std::move(sys);
    // スロット数（config.json の "scene"."maxCameras"、exe 引数 --max-cameras で
    // 上書き）。カメラ 0（エディタカメラ）は必ず要るので 1 未満にはしない。
    // 極端な値はページ・受け口・スレッドを無駄に増やすだけなので
    // ed::kMaxCameraSlots で止める。
    constexpr std::size_t kSlotsMax = std::size_t(ed::kMaxCameraSlots);
    std::size_t slots = sys_.maxCameras;
    if (slots < 1) slots = 1;
    if (slots > kSlotsMax) {
        LOGW("scene", "max cameras %zu is excessive - clamped to %zu", slots, kSlotsMax);
        slots = kSlotsMax;
    }
    // cameraConfigs() のぶんが最初から有効で（スロット数を超えるぶんは
    // 落とす）、残りは「カメラを追加」で有効になるまで一覧に出ない予備。
    const auto cfgs = cameraConfigs();
    for (std::size_t i = 0; i < slots; ++i) {
        const CameraObject::Config cfg =
            (i < cfgs.size()) ? cfgs[i] : cfgs.empty() ? CameraObject::Config{}
                                                       : cfgs[0];
        cameras_.push_back(std::make_unique<CameraObject>(cfg));
        // One controller per camera; they act on the same bodies but hold
        // separate selections.
        controllers_.push_back(
            std::make_unique<BoxController>(boxControllerConfig()));
        camerasActive_.push_back(i < cfgs.size() ? 1 : 0);
    }
    // 掴み用の配列（奥行きの記憶と引っぱり線）はここで作り切る。カメラは
    // 固定プールなので後から増えない = 描画スレッドが読んでいる最中に
    // 配列が伸びる、が起きない。
    ensureGrabState();
    touchQueue_.resize(cameras_.size() + 2);  // カメラごとのカーソルと、両手
    // UI の入力が最初（選んでいる UI の枠・つまみを押したら、後ろのハンドルや物を
    // 掴まない。当たらなければ pick を素通し）。select.ui・edit.ui.*・pick / drag /
    // release を取る。シミュレート中はボタンの押下も取る（クリックの優先順位はボタンが
    // 最初）。edit.ui.* は EditorComponent（main が後で登録する、edit.* を全部
    // 受け止める係）より先に取る必要があるので、ここで最初に登録する。
    addComponent(std::make_unique<UiInputComponent>(cameras_.size()));
    // 次がギズモ。pick / drag をカメラやグラブより先に見て、ハンドルに
    // 当たっていればそこで止める（選択し直しや自由移動をさせないため）。
    addComponent(std::make_unique<GizmoComponent>(cameras_.size()));
    addComponent(std::make_unique<CameraControlComponent>());
    addComponent(std::make_unique<BoxControlComponent>());
    // UI の描画。onRender（ロックの中）はカメラの写しだけで、組み立てと転送は
    // ロックの外の onRenderUnlocked（オブジェクト一覧は読めない）。コマンドを
    // 取らないので並びは入力に影響せず、overlay は他の部品の姿勢に依らないので
    // 順番も問わない。3D の板（後の PR）で車体・プレハブの姿勢が要るなら、その
    // 姿勢を onRender（ロックの中）で写し、組み立てはロックの外で行う（写す姿勢を
    // 他の部品の onRender が決めるなら、その部品より後に登録する）。
    addComponent(std::make_unique<UiRenderComponent>());
}

// 前方宣言の型（TerrainLibrary / TerrainUndoStack）の unique_ptr を壊すので、
// 完全な型が見えるここで定義する。
// 係（コンポーネント）を**メンバより先に**壊す。メンバは宣言の逆順で
// 壊れるので、既定のままだと editor_（components_ の後ろに宣言）が先に
// 消え、その間に別スレッドを持つ係（AutoGenComponent の生成スレッドが
// 結果を EditorState へ積む）が消えたものを触りうる。
Scene::~Scene() { components_.clear(); }

bool Scene::cameraRay(std::size_t cameraIndex, double ndcX, double ndcY,
                      scenemath::Basis& basis, scenemath::Vec3& dir) const {
    if (cameraIndex >= cameras_.size()) return false;
    basis = scenemath::cameraBasis(*cameras_[cameraIndex]);
    if (!basis.valid) return false;
    dir = scenemath::rayThrough(basis, ndcX, ndcY, renderer_.verticalFovDegrees(),
                                renderer_.aspect());
    return true;
}

namespace scene_detail {

void pickVolumes(const ed::BodyDesc& d, const BodyTransform& t,
                 const std::vector<ed::PrefabDesc>& prefabs, std::vector<PickVolume>& out,
                 const NodeBeamBoundsFn* nodeBeamBounds) {
    auto box = [&out](const BodyTransform& pose, double hx, double hy, double hz) {
        PickVolume v;
        v.pose = pose;
        v.half = scenemath::Vec3(hx, hy, hz);
        out.push_back(v);
    };
    auto ball = [&out](const BodyTransform& pose, double r) {
        PickVolume v;
        v.pose = pose;
        v.sphere = true;
        v.radius = r;
        out.push_back(v);
    };
    if (d.shape == ed::ShapeKind::Box) {
        box(t, d.size.x * 0.5, d.size.y * 0.5, d.size.z * 0.5);
    } else if (d.shape != ed::ShapeKind::None) {
        ball(t, d.radius());
    }
    // ノード＆ビーム構造: 代理の姿勢（網の構造のノードに当てはめた姿勢）に置いた、静止位置の
    // 外接箱（資産のローカル）。
    scenemath::Vec3 lo, hi;
    if (!d.nodebeam.empty() && nodeBeamBounds && (*nodeBeamBounds)(d.nodebeam, lo, hi)) {
        const scenemath::Quat q(t.qw, t.qx, t.qy, t.qz);
        const scenemath::Vec3 c = scenemath::Vec3(t.px, t.py, t.pz) + q * ((lo + hi) * 0.5);
        BodyTransform bt = t;
        bt.px = c.x();
        bt.py = c.y();
        bt.pz = c.z();
        const scenemath::Vec3 h = (hi - lo) * 0.5;
        box(bt, h.x(), h.y(), h.z());
    }
    // 部品（車体に固定のものだけ。車輪に付く部品は走行中に動くので外す）。
    // 付いていない車両の暗黙の見た目は車輪だけ（どれもソケット付き）なので当たらない。
    const ed::PrefabDesc* prefab = nullptr;
    if (!d.prefab.empty()) {
        for (const auto& p : prefabs) {
            if (p.name == d.prefab) prefab = &p;
        }
    }
    if (!prefab) return;
    const scenemath::Quat rot(t.qw, t.qx, t.qy, t.qz);
    const scenemath::Vec3 pos(t.px, t.py, t.pz);
    for (const ed::PartDesc& part : prefab->parts) {
        if (!part.socket.empty() || part.kind == ed::PartKind::Mesh) continue;
        const scenemath::Vec3 wp =
            pos + rot * scenemath::Vec3(part.position.x, part.position.y, part.position.z);
        const scenemath::Quat wq =
            rot * scenemath::quatFromEulerDegrees(part.rotation.x, part.rotation.y, part.rotation.z);
        BodyTransform pt;
        pt.px = wp.x();
        pt.py = wp.y();
        pt.pz = wp.z();
        pt.qw = wq.w();
        pt.qx = wq.x();
        pt.qy = wq.y();
        pt.qz = wq.z();
        if (part.kind == ed::PartKind::Sphere) {
            ball(pt, part.size.x * 0.5);
        } else if (part.kind == ed::PartKind::Cylinder) {
            // 軸 X の円柱は長さ x・直径 y の箱で近似（選択判定なので十分）。
            box(pt, part.size.x * 0.5, part.size.y * 0.5, part.size.y * 0.5);
        } else {
            box(pt, part.size.x * 0.5, part.size.y * 0.5, part.size.z * 0.5);
        }
    }
}

}  // namespace scene_detail

std::size_t Scene::pickBoxAt(double ndcX, double ndcY,
                             std::size_t cameraIndex) {
    // Ray from the camera through the clicked point, intersected with every
    // object. Done here rather than through the collision engine so it behaves
    // the same on the Core and Multicore backends.
    scenemath::Basis basis;
    scenemath::Vec3 dir;
    if (!cameraRay(cameraIndex, ndcX, ndcY, basis, dir)) return BoxController::kNone;

    // オブジェクトごとに形と大きさが違うので、姿勢は共有スナップショットから
    // 取る（HTTP/INPUT スレッドから物理世界を読まないため）。
    std::vector<BodyTransform> poses;
    {
        std::lock_guard<std::mutex> pl(poseMutex_);
        poses = latestPoses_;
    }
    // プレハブの部品にも当てる（階段の段・車のキャビンをクリックしても
    // その持ち主が選べる）。一覧のコピーは editor のロック（objects より先に
    // 取る = ロック順 objects → editor を守るため、objects を取る前に済ます）。
    const std::vector<ed::PrefabDesc> prefabs = editor_.prefabAssets();
    // ノード＆ビーム構造の外接箱（名前ごとに 1 回だけ数える）。
    std::map<std::string, std::pair<scenemath::Vec3, scenemath::Vec3>> nbBox;
    for (const auto& nb : editor_.nodeBeamAssets()) {
        wizengine::nodebeam::Vec3 l, h;
        if (!wizengine::nodebeam::restBounds(nb, l, h)) continue;
        nbBox[nb.name] = {scenemath::Vec3(l.x, l.y, l.z), scenemath::Vec3(h.x, h.y, h.z)};
    }
    const NodeBeamBoundsFn nodeBeamBounds = [&nbBox](const std::string& name, scenemath::Vec3& l,
                                                     scenemath::Vec3& h) {
        const auto it = nbBox.find(name);
        if (it == nbBox.end()) return false;
        l = it->second.first;
        h = it->second.second;
        return true;
    };

    std::unique_lock<std::mutex> lk(objectsMutex_);
    std::size_t best = BoxController::kNone;
    double bestT = 0.0;
    std::vector<PickVolume> volumes;
    for (std::size_t i = 0; i < boxes_.size() && i < poses.size(); ++i) {
        if (!boxes_[i].alive) continue;
        volumes.clear();
        pickVolumes(boxes_[i].desc, poses[i], prefabs, volumes, &nodeBeamBounds);
        for (const PickVolume& v : volumes) {
            const double hit = v.sphere ? scenemath::rayHitsSphere(basis.eye, dir, v.pose, v.radius)
                                        : scenemath::rayHitsBox(basis.eye, dir, v.pose, v.half);
            if (hit < 0.0) continue;
            if (best == BoxController::kNone || hit < bestT) {
                best = i;
                bestT = hit;
            }
        }
    }
    // シミュレート中の掴めない物（<body grabbable="false">）は選ばない。当たりは止めるので、
    // その後ろの物も掴まない（部屋の壁越しに外の物を掴まない）。エディタの選択はそのまま。
    if (best != BoxController::kNone && mode() != ed::AppMode::Editor &&
        !boxes_[best].desc.grabbable) {
        best = BoxController::kNone;
    }
    lk.unlock();

    // エディタカメラの pick はオブジェクト選択（または空クリック）なので、
    // ライト / カメラのエディタ選択はここで外れる。アイコンに当たった pick は
    // GizmoComponent が先に消費していて、ここへは来ない。
    if (cameraIndex == editorCamera()) editor_.clearSel();
    controllers_[cameraIndex]->setSelected(best);
    return best;
}

std::size_t Scene::editorCamera() const {
    return sys_.editorCamera < cameras_.size() ? sys_.editorCamera : 0;
}

int Scene::cameraViewIndex(std::size_t index) const {
    return index < cameras_.size() && cameraActive(index) ? cameras_[index]->viewIndex() : -1;
}

bool Scene::editsFrom(std::size_t cam) const {
    return sys_.editorEnabled && cam == editorCamera() && editor_.isEditor();
}

bool Scene::editsUiFrom(std::size_t cam) const {
    return editsFrom(cam) && editor_.prefabEditObject() < 0 && editor_.nodeBeamEditObject() < 0;
}

void Scene::setEditorSel(std::size_t cam, EditorState::SelKind kind, int index, int sub) {
    if (cam < controllers_.size()) controllers_[cam]->setSelected(BoxController::kNone);
    editor_.setSel(kind, index, sub);
}

// 実行時に変わりうる値は EditorState の設定が正。SceneConfig.h の定数は
// その初期値（build() で流し込む）。ここを経由させておくと、ブラウザで
// 変えた値・保存した値・起動時の既定値が同じ 1 か所から出てくる。
int Scene::substeps() const {
    return editor_.sim().substeps;
}

int Scene::solverIterations() const {
    return editor_.sim().iterations;
}

int Scene::physicsHz() const {
    return editor_.sim().hz;
}

double Scene::collisionEnvelope() const {
    return editor_.sim().envelope;
}

double Scene::contactRecovery() const {
    return editor_.sim().recovery;
}

bool Scene::idleWhenUnwatched() const {
    return sys_.idleWhenUnwatched;
}

bool Scene::editorEnabled() const {
    return sys_.editorEnabled;
}

void Scene::build() {
    // SceneConfig.h の定数を「エディタ文書の初期値」として EditorState に
    // 入れる。以後はこちらが正になり、ブラウザからの変更・保存・読み込みが
    // 同じ経路を通る。
    {
        ed::SimSettings s;
        s.gravity = kGravityY;
        s.hz = kPhysicsHz;
        s.substeps = kSubsteps;
        s.iterations = kSolverIterations;
        s.envelope = kCollisionEnvelope;
        s.recovery = kContactRecovery;
        s.friction = kFriction;
        s.restitution = kRestitution;
        s.linearDamping = kLinearDamping;
        s.angularDamping = kAngularDamping;
        s.sleeping = kSleepingEnabled;
        editor_.setSim(s);
    }
    // エディタ機能の無い起動（Window モード）は必ずシミュレートから。
    editor_.setMode(sys_.editorEnabled ? sys_.startMode : ed::AppMode::Simulate);
    editor_.refreshSceneFiles();
    editor_.refreshLibraries();  // イベント・計算式・プレハブ・メッシュの一覧
    // テレインの一覧（アセットパネルのタイル）。起動シーンが読めなかった・
    // テレインを持たないときも一覧は要るので、読込とは別に 1 回取る。
    refreshTerrainFiles();

    // Must precede body creation.
    configurePhysicsDefaults();
    applySimSettings();  // 重力・摩擦・減衰・スリープ・反復回数
    envelopeStale_ = false;  // まだ何も作っていない
    // Ground: 物理の床はここで作る（物理は最初のステップから要る）。見える
    // 地面と環境光は desc + dirty で持ち、最初の applyToRenderer（RENDER
    // スレッド）が作る - シーン読込による実行時の差し替えと同じ経路に揃える。
    // 既定値は GroundDesc / EnvironmentDesc（EditorTypes.h）のまま。
    rebuildGroundBody();

    // シーンの初期ライトを編集可能な設計値として取り込む。実体（Filament の
    // ライト）は RENDER スレッドが最初の applyToRenderer（syncLights）で作る。
    for (const auto& desc : lightConfigs()) {
        LightItem item;
        item.desc = desc;
        lights_.push_back(item);
    }

    // 既定のイベントアセット（マウス操作スクリプト）。起動シーンがイベントの
    // 節を持っていればそちらで上書きされ、読めなければこのまま - どちらでも
    // 「掴んだら動く」が最初から効く。
    resetEventsToDefaults();

    renderer_.configureHighlightColors(cameraColors());
    // One line per camera, in that camera's colour.
    {
        std::vector<filament::math::float3> lineColors;
        for (std::size_t c = 0; c < cameras_.size(); ++c) {
            lineColors.push_back(cameraColor(c));
        }
        renderer_.configureGrabLines(lineColors);
    }
    // ギズモの線。色ごとに 1 レンダラブルで、中身は毎フレーム書き換える。
    renderer_.configureLineBatches(gizmo::batchColors(), gizmo::kMaxSegments);
    // Y=0 グリッド用の細線セット（作成順 = gizmo::kGridSet* の番号）。
    // 中身は GizmoComponent が表示状態や間隔の変わったときに入れる。
    for (const auto& c : gizmo::gridColors()) renderer_.addLineSet(c);

    // ---- シーンの中身は文書（XML）から ------------------------------------
    // 以前ここにあった格子の自動生成は廃止した。オブジェクトの配置・glTF
    // モデルの割り当てはすべて assets/scenes/*.xml が持ち、コード側は
    // config.json の "scene"."startupScene"（既定 "default"）を読むだけ。読めなければ警告を出して
    // 空のシーン（地面のみ）で起動する - ブラウザから別のシーンを読み込めば
    // よいので、起動は止めない。
    const std::string& startup = sys_.startupScene;
    if (!startup.empty()) {
        ed::SceneDocument doc;
        std::string reason;
        if (readSceneDocument(startup, doc, reason)) {
            loadDocument(doc, false);
            editor_.setSceneFile(startup);
            // 起動時の読込は今も警告の件数を出していないので 0。
            editor_.setStatus("読み込みました: " + startup + loadStatusSuffix(0));
            LOGI("scene", "startup scene '%s' loaded (%zu bodies, %zu meshes)",
                 startup.c_str(), doc.bodies.size(), doc.meshes.size());
        } else {
            LOGW("scene", "startup scene '%s' not loaded: %s (starting empty)",
                 startup.c_str(), reason.c_str());
        }
    }
    // 起動シーンが Core 専用の機能（ケーブルなど）を使っていれば、ここで
    // 切り替えておく（読めなかったときも既定の系を確認する）。
    syncBackend();
    snapshot();  // initial poses so the first frame shows the boxes in place
}

void Scene::configurePhysicsDefaults() {
    physics_.setCollisionTolerances(kCollisionEnvelope, kCollisionMargin);
    physics_.setContactSettings(kContactRecovery, kSolverTolerance);
    physics_.setRollingFriction(kRollingFriction, kSpinningFriction);
}

void Scene::stepPhysics(double dt) {
    for (auto& c : components_) c->onPhysicsStep(*this, dt);
    for (auto& obj : boxes_) {
        if (!obj.alive) continue;
        for (auto& a : obj.actions) a->onPhysicsStep(obj, physics_, dt);
    }
    physics_.step(dt);
    // 破断したジョイントを文書の番号に引き直してイベントへ渡し、反力の計測値
    // を更新する（どちらもこのステップの結果）。
    for (const std::size_t phys : physics_.takeBrokenJoints()) {
        for (std::size_t i = 0; i < jointPhysIds_.size(); ++i) {
            if (jointPhysIds_[i] == phys) graphRt_.brokenJoints.push_back(int(i));
        }
    }
    updateJointStats();
    if (solid_.index >= 0) updateSolid();
    updateContactStats(true);
    // イベントグラフは step の後: 衝突トリガーはこのステップが作った接触を
    // 見る（前に置くと 1 ステップ古い接触に反応する）。
    runEventGraph(dt);
    simClock_ += dt;
    snapshot(false);  // 物理の連続した動き（描画が補間でつないでよい）
    // イベントが頼んだシーンの切り替え（LoadScene）。イベントの実行を終えてから
    // 一覧を作り直す。読み込んだシーンで走らせ直す（フェードがあれば暗くし始めて、
    // 暗くなりきったステップで切り替える。SceneSwitch.cpp）。
    if (sceneSwitchPending_) startSceneSwitch();
    advanceSceneFade();
}

void Scene::endPhysicsPass() {
    const double wall = wizengine::steadyNowSeconds();
    pullDeformableTerrain();  // 掘れる地面（v34）の高さを描画の格子へ（張っていなければ何もしない）
    pullShafts();             // シャフト網（v35）の状態（張っていなければ何もしない）
    // 流体粒子の位置（描画が補間する 2 フレームと同じ区切りで写す。ロックの外で
    // Chrono から読む = 物理スレッドなので触ってよい）。
    std::vector<std::vector<float>> fluidPts;
    if (fluidLive_ && physics_.hasFluid()) {
        fluidPts.resize(1);
        physics_.fluidParticlePositions(fluidPts[0]);
    }
    {
        std::lock_guard<std::mutex> lk(poseMutex_);
        latestFluid_.swap(fluidPts);
        // 前回のフレームの入れ物を使い回す（毎パスの確保を避ける）。
        std::swap(framePrev_, frameCur_);
        frameCur_.poses = latestPoses_;
        frameCur_.soft = latestSoft_;
        frameCur_.cables = latestCables_;
        frameCur_.fluid = latestFluid_;
        frameCur_.fade = latestFade_;
        frameCur_.simTime = simClock_;
        frameCur_.wallTime = wall;
        frameCur_.timeScale = timeScale_.load();
        frameCur_.cut = poseCut_;
        frameCur_.valid = true;
    }
    for (auto& c : components_) c->onPhysicsPassEnd(*this);
}

void Scene::pausedPhysicsPass() {
    for (auto& c : components_) c->onPhysicsPaused(*this);
}

void Scene::updateJointStats() {
    std::vector<JointStat> stats(jointPhysIds_.size());
    for (std::size_t i = 0; i < jointPhysIds_.size(); ++i) {
        const std::size_t phys = jointPhysIds_[i];
        if (phys == PhysicsWorld::kInvalidJoint) continue;
        stats[i].broken = physics_.jointBroken(phys);
        stats[i].enabled = physics_.jointEnabled(phys);
        if (!stats[i].broken) {
            stats[i].measured = physics_.jointReaction(phys, stats[i].force, stats[i].torque);
        }
    }
    std::lock_guard<std::mutex> lk(poseMutex_);
    jointStats_.swap(stats);
}

std::vector<Scene::JointStat> Scene::jointStats() {
    std::lock_guard<std::mutex> lk(poseMutex_);
    return jointStats_;
}

void Scene::updateContactStats(bool collect) {
    std::vector<ContactStat>& stats = contactScratch_;
    stats.clear();
    stepContacts_.clear();
    if (collect) {
        stepContacts_ = physics_.activeContacts();
        // physId -> オブジェクト番号。ボディは他にも居る（地面・静的メッシュ・
        // 作り直しで退場した旧ボディ）ので、生きている物だけを引く
        // （SceneEvents の衝突トリガーと同じ寄せ方）。
        std::map<std::size_t, int> byPhys;
        for (std::size_t i = 0; i < boxes_.size(); ++i) {
            if (boxes_[i].alive && boxes_[i].physId != GameObject::kInvalidId) {
                byPhys[boxes_[i].physId] = int(i);
            }
        }
        auto isGround = [this](std::size_t id) {
            return id == groundPhysId_ || isTerrainBody(id);
        };
        for (const ContactInfo& c : stepContacts_) {
            if (stats.size() >= kMaxContactStats) break;
            int a = 0, b = 0;
            const auto ia = byPhys.find(c.a);
            const auto ib = byPhys.find(c.b);
            if (ia != byPhys.end()) a = ia->second;
            else if (isGround(c.a)) a = -1;
            else continue;  // 退場済みボディや静的メッシュは出さない
            if (ib != byPhys.end()) b = ib->second;
            else if (isGround(c.b)) b = -1;
            else continue;
            if (a == -1 && b == -1) continue;  // 床とテレイン（どちらも固定）
            ContactStat s;
            s.a = a;
            s.b = b;
            s.force = c.force;
            s.normalForce = c.normalForce;
            s.nx = c.nx;
            s.ny = c.ny;
            s.nz = c.nz;
            s.depth = c.depth;
            if (s.a > s.b) {  // 番号順に揃え、法線は a -> b のまま保つ
                std::swap(s.a, s.b);
                s.nx = -s.nx;
                s.ny = -s.ny;
                s.nz = -s.nz;
            }
            stats.push_back(s);
        }
    }
    std::lock_guard<std::mutex> lk(poseMutex_);
    contactStats_.swap(stats);
}

std::vector<Scene::ContactStat> Scene::contactStats() {
    std::lock_guard<std::mutex> lk(poseMutex_);
    return contactStats_;
}

// エディタモードの 1 パス。積分しない代わりに、掴んでいる物の置き直しと
// 姿勢スナップショットの更新だけを行う。物理スレッドから呼ぶこと。
void Scene::stepEditor(double dt) {
    for (auto& c : components_) c->onEditorStep(*this, dt);
    // ソフトボディの拡縮は粒子の作り直しなので、ギズモのドラッグが落ち着く
    // まで待ってからまとめて反映する（resizeObject がタイマーを積む）。
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        GameObject& obj = boxes_[i];
        if (!obj.alive || obj.softRebuildTimer <= 0.0) continue;
        obj.softRebuildTimer -= dt;
        if (obj.softRebuildTimer <= 0.0 && obj.physDirty) rebuildBody(i);
    }
    snapshot();
}

// Put everything back where it was placed. Called from the browser (Reset) and
// whenever the simulation is stopped.
void Scene::reset() {
    resetSolid();
    {
        std::lock_guard<std::mutex> lk(postMutex_);
        postedKeys_.clear();
        heldKeys_.clear();
    }
    // /scene の poseTime は「置き直してから何秒」で返す（/stats の simTime と同じ
    // 数え方。simClock_ 自体はフェードの予定に使うので戻さない）。
    poseTimeBase_ = simClock_;
    // 切り替えのフェードの途中なら、暗転ごと捨てる（Reset はその場で最初から）。
    cancelSceneTransition();
    // イベントの実行状態と、アクションが加えた上書き（色・ライト・固定）も
    // やり直しにする - Reset は「シミュレートを最初から」の意味なので。
    resetGraphRuntime();
    // イベントでシーンを切り替えていたら、切り替える前のシーンから始め直す（Reset は
    // 「シミュレートを最初から」= 止めて始め直したのと同じ）。
    if (restoreSwitchedScene()) {
        endSimulationRun();
        beginSimulationRun();
        snapshot();
        editor_.setStatus("切り替える前のシーン " + sceneLabel(editor_.sceneFile()) +
                          " から始め直しました");
        return;
    }
    // 流体粒子も最初の並びへ（設計が変わっていれば系ごと作り直す = 下の置き直し・
    // wakeAll・snapshot もそこで済んでいる）。
    if (resetFluid()) return;
    // エンベロープを変えていたら、形を新しい値で作り直す（同じく、下の置き直しまで済む）。
    if (envelopeStale_) {
        rebuildPhysicsWorld(physics_.backend(), physics_.contactMethod());
        return;
    }
    // シミュレート中はジョイントとケーブルも開始と同じく張り直す: 置き直しただけでは、
    // イベントが書き換えたモータの目標値・切れたジョイント・速度モータが積分している
    // 角度が前の走行のまま残り、置き直した姿勢と食い違って暴れた（Chrono の Core で
    // mechanisms.xml の腕が Reset の直後に飛んだ）。
    const bool simulating = editor_.mode() == ed::AppMode::Simulate;
    if (simulating) {
        removeAllCables();
        physics_.removeAllJoints();
        jointPhysIds_.clear();
    }
    restoreAuthoredPoses();
    if (simulating) {
        buildJoints();
        buildCables();
    }
    physics_.wakeAll();  // last: it also rebuilds the solver layout
    snapshot();
}

void Scene::restoreAuthoredPoses() {
    // 2 体の接触を切る / 戻す（約束 v30）: 制御器が切った組を全部戻す。
    physics_.enableAllPairContacts();
    for (auto& obj : boxes_) {
        if (!obj.alive || obj.physId == GameObject::kInvalidId) continue;
        // 休ませる / 戻す（約束 v22）: 制御器が変えた状態を文書の値へ戻す。置き直しの前に
        // 戻す（戻すときに速度を捨てるので、初速は下で与える）。状態が同じなら何もしない。
        physics_.setBodyEnabled(obj.physId, obj.desc.enabled);
        // 触れたら動かす（約束 v43）で動く物へ戻したキネマティックを戻す。
        if (obj.desc.kinematic && !obj.desc.release.empty()) physics_.setBodyKinematic(obj.physId, true);
        const ChVector3d p(obj.desc.position.x, obj.desc.position.y,
                           obj.desc.position.z);
        physics_.placeBody(obj.physId, p, quatFromEuler(obj.desc.rotation));
        // 初速（文書の velocity / angvel）。置き直しは速度を捨てるので、その
        // 後に与える。エディタ中は積分しないので残っていても動かない。
        const ed::Vec3d& v = obj.desc.velocity;
        const ed::Vec3d& w = obj.desc.angularVelocity;
        // キネマティックは 0 も書く（制御器が変えた速度を開始の値へ戻す）。
        if (obj.desc.kinematic || v.x != 0.0 || v.y != 0.0 || v.z != 0.0 || w.x != 0.0 ||
            w.y != 0.0 || w.z != 0.0) {
            physics_.setBodyVelocity(
                obj.physId, ChVector3d(v.x, v.y, v.z),
                ChVector3d(w.x * kDegToRad, w.y * kDegToRad, w.z * kDegToRad));
        }
    }
}

// ---- エディタ実装 ----------------------------------------------------------
// ここから下はすべて PHYSICS スレッドから呼ばれる（PhysicsWorld を触るのが
// そのスレッドだけ、という約束を守るため）。

void Scene::applySimSettings() {
    const ed::SimSettings s = editor_.sim();
    physics_.setGravity(s.gravityX, s.gravity, s.gravityZ);
    gravityKindApplied_ = s.gravityField == "point" ? 1 : s.gravityField == "linear" ? 2 : 0;
    gravityApplied_[0] = s.gravityCenterX;
    gravityApplied_[1] = s.gravityCenterY;
    gravityApplied_[2] = s.gravityCenterZ;
    gravityApplied_[3] = s.gravityStrength;
    physics_.setGravityField(gravityKindApplied_,
                             chrono::ChVector3d(s.gravityCenterX, s.gravityCenterY,
                                                s.gravityCenterZ),
                             s.gravityStrength);
    physics_.setSurfaceMaterial(s.friction, s.restitution);
    physics_.setDamping(s.linearDamping, s.angularDamping);
    physics_.setSleepingEnabled(s.sleeping, kSleepSeconds, kSleepMinLinVel,
                                kSleepMinAngVel);
    physics_.setSmcDefaults(s.young, s.poisson);
    // 積分器とソルバは Core だけ切り替わる（Multicore は自前のステッパと
    // APGD）。既定以外を頼まれて効かないときだけ 1 回伝える。
    static bool warnedInteg = false, warnedSolver = false, warnedCable = false;
    if (!physics_.setIntegrator(s.integrator) && s.integrator != "euler" && !warnedInteg) {
        warnedInteg = true;
        LOGW("editor", "integrator '%s' is not available on the %s backend - "
                       "keeping the default", s.integrator.c_str(), physics_.backendName());
    }
    // ケーブル（FEA）は剛性行列を扱えるソルバが要る。Chrono の bb は剛性
    // 行列があると例外を投げ（実機で確認）、apgd / psor / jacobi は Schur 補元
    // で解くので剛性を黙って無視する。剛性と NSC の接触を同時に解けるのは
    // admm だけなので、ケーブルのある系では admm に置き換える（minres と
    // 直接法は線形ソルバ = contact="smc" のときだけ PhysicsWorld がそのまま使う）。
    std::string solver = s.solver;
    if (physics_.backend() == PhysicsBackend::Core && editor_.cableCount() > 0 &&
        !ed::solverHandlesStiffness(solver)) {
        if (!warnedCable) {
            warnedCable = true;
            LOGW("editor", "solver '%s' cannot handle FEA stiffness - using admm while the "
                           "scene has cables", solver.c_str());
        }
        solver = "admm";
    }
    if (!physics_.setSolver(solver) && solver != "bb" && !warnedSolver) {
        warnedSolver = true;
        LOGW("editor", "solver '%s' is not available on the %s backend - "
                       "keeping the default", solver.c_str(), physics_.backendName());
    }
    // ソルバを替えると反復回数の器も替わるので、その後に入れる。
    physics_.setSolverIterations(s.iterations);
    physics_.setContactRecoverySpeed(s.recovery);
    applyCollisionEnvelope();
    physics_.setMaterialCombine(s.combine == "average" ? CombineMode::Average
                                : s.combine == "max"   ? CombineMode::Max
                                                       : CombineMode::Min);
}

void Scene::applyCollisionEnvelope() {
    const double env = editor_.sim().envelope;
    if (env != envelopeApplied_) {
        envelopeApplied_ = env;
        envelopeStale_ = true;
    }
    physics_.setCollisionTolerances(env, env);
}

void Scene::setGravityOverride(const double v[4]) {
    const ed::SimSettings s = editor_.sim();
    const int kind = s.gravityField == "point" ? 1 : s.gravityField == "linear" ? 2 : 0;
    const double doc[4] = {s.gravityCenterX, s.gravityCenterY, s.gravityCenterZ,
                           s.gravityStrength};
    double want[4];
    bool written = false;
    for (int i = 0; i < 4; ++i) {
        const bool w = std::isfinite(v[i]);
        written = written || w;
        want[i] = w ? v[i] : doc[i];
    }
    if (written && kind == 0 && !gravityOverrideWarned_) {
        gravityOverrideWarned_ = true;
        LOGW("control", "gravity:<quantity> is written but the scene has a uniform gravity - "
                        "set <option gravityfield=\"point|linear\"> (ignored)");
    }
    bool same = kind == gravityKindApplied_;
    for (int i = 0; i < 4 && same; ++i) same = want[i] == gravityApplied_[i];
    if (same) return;
    gravityKindApplied_ = kind;
    for (int i = 0; i < 4; ++i) gravityApplied_[i] = want[i];
    physics_.setGravityField(kind, chrono::ChVector3d(want[0], want[1], want[2]), want[3]);
}

double Scene::gravityFieldNow(int index) const {
    return (index >= 0 && index < 4) ? gravityApplied_[index] : 0.0;
}

std::size_t Scene::jointBodyId(int objectIndex) const {
    if (objectIndex < 0) return groundPhysId_;  // -1 = 地面（ワールド）
    const std::size_t i = std::size_t(objectIndex);
    if (i >= boxes_.size() || !boxes_[i].alive) return GameObject::kInvalidId;
    return boxes_[i].physId;
}

void Scene::buildJoints() {
    physics_.removeAllJoints();
    graphRt_.brokenJoints.clear();
    const auto joints = editor_.joints();
    jointPhysIds_.assign(joints.size(), PhysicsWorld::kInvalidJoint);
    std::size_t made = 0;
    for (std::size_t i = 0; i < joints.size(); ++i) {
        const ed::JointDesc& j = joints[i];
        const std::size_t a = jointBodyId(j.bodyA);
        const std::size_t b = jointBodyId(j.bodyB);
        if (a == GameObject::kInvalidId || b == GameObject::kInvalidId) {
            LOGW("editor", "joint '%s': endpoint is gone - skipped",
                 j.name.c_str());
            continue;
        }
        JointSpec spec = toJointSpec(j);  // 度 → rad はここで済む
        spec.bodyA = a;
        spec.bodyB = b;
        const std::size_t id = physics_.addJoint(spec);
        jointPhysIds_[i] = id;
        if (id != PhysicsWorld::kInvalidJoint) ++made;
        // 開始時に外しておくジョイント（約束 v25）。開始・Reset・編集のたびにここを通る。
        if (id != PhysicsWorld::kInvalidJoint && !j.enabled) physics_.setJointEnabled(id, false);
    }
    if (!joints.empty()) {
        LOGI("editor", "joints: %zu / %zu created", made, joints.size());
    }
    buildContactReleases();
    buildShafts();  // シャフト網（v35）はジョイントの番号を使うので、張り直すたびに張り直す
    updateJointStats();
}

// 触れたら外す（約束 v42）: release の文字が同じジョイントを 1 つの決まりにまとめ、両側の名前を
// ボディの番号の組にする（名前の物が無ければ名前がその文字で始まる物の全部。制御器の touching と同じ）。
void Scene::buildContactReleases() {
    physics_.clearContactReleases();
    const auto joints = editor_.joints();
    // release の文字 → {ジョイント, 動く物へ戻すキネマティックのボディ（約束 v43）}
    std::map<std::string, std::pair<std::vector<std::size_t>, std::vector<std::size_t>>> groups;
    for (std::size_t i = 0; i < joints.size(); ++i) {
        if (joints[i].release.empty() || jointPhysIds_[i] == PhysicsWorld::kInvalidJoint) continue;
        groups[joints[i].release].first.push_back(jointPhysIds_[i]);
    }
    for (std::size_t i = 0; i < objectCount(); ++i) {
        const GameObject& o = object(i);
        if (!o.alive || !o.desc.kinematic || o.desc.release.empty()) continue;
        const std::size_t id = bodyPhysId(int(i));
        if (id != GameObject::kInvalidId) groups[o.desc.release].second.push_back(id);
    }
    for (const auto& g : groups) {
        const auto c = g.first.find(':');
        const std::string names[2] = {g.first.substr(0, c), g.first.substr(c + 1)};
        std::vector<std::size_t> side[2];
        for (int k = 0; k < 2; ++k) {
            for (int pass = 0; pass < 2 && side[k].empty(); ++pass) {
                for (std::size_t i = 0; i < objectCount(); ++i) {
                    const GameObject& o = object(i);
                    if (!o.alive) continue;
                    const bool hit = pass == 0 ? o.desc.name == names[k]
                                               : o.desc.name.compare(0, names[k].size(), names[k]) == 0;
                    if (!hit) continue;
                    const std::size_t id = bodyPhysId(int(i));
                    if (id != GameObject::kInvalidId) side[k].push_back(id);
                }
            }
        }
        if (side[0].empty() || side[1].empty()) {
            LOGW("editor", "release=\"%s\": no body named (or starting with) one side - ignored",
                 g.first.c_str());
            continue;
        }
        physics_.addContactRelease(side[0], side[1], g.second.first, g.second.second);
        LOGI("editor", "release=\"%s\": %zu joints, %zu kinematic bodies to wake, bodies %zu / %zu",
             g.first.c_str(), g.second.first.size(), g.second.second.size(), side[0].size(), side[1].size());
    }
}

void Scene::beginSimulationRun() {
    // 文書が Core 専用の機能を使っていれば、まず系を切り替える（全部
    // 作り直すので、下の physDirty の反映もそこで済む）。
    const bool rebuilt = syncBackend();
    // 次のときも系ごと作り直す（syncBackend が作り直したばかりなら要らない）:
    //  * 前の開始で作った流体粒子が系に残っている（Multicore のデータマネージャは
    //    粒子を外せない = 足すと二重になる。FluidParticles.h）
    //  * 捨てたボディが Multicore の系に残っている（外せないので退避しただけ。
    //    イベントでシーンを切り替える・やり直すたびに前のシーンのぶんが溜まり、衝突系と
    //    ソルバが毎ステップ見続けて重くなる）
    //  * エンベロープを変えた後（形が古い値で作られている。applyCollisionEnvelope）
    // エディタから始めるときは作り直しがジョイントを張らない。シミュレート中のまま
    // 始め直すとき（イベントのシーンの切り替え・Reset で戻すとき）は、作り直しが
    // ジョイント・ケーブル・流体粒子まで作る（下の build* が張り直す / 粒子は二重に
    // 足さない）。
    if (!rebuilt &&
        (physics_.hasFluid() || physics_.retiredBodiesInSystem() > 0 || envelopeStale_)) {
        rebuildPhysicsWorld(physics_.backend(), physics_.contactMethod());
    }
    // エディタ中に形や大きさを変えたぶんを、ここでまとめて実体に反映する。
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (boxes_[i].alive && boxes_[i].physDirty) rebuildBody(i);
    }
    // テレインに安全網（外接箱）で粗く当たる物を
    // 知らせる（同じ顔ぶれなら繰り返さない）。
    warnTerrainPassThrough();
    // 設計どおりの姿勢から始める。ジョイントはここで作り直す:
    // エディタで物を動かしたあとも、拘束が今の位置に合った状態で張られる。
    restoreAuthoredPoses();
    applySimSettings();
    buildJoints();
    buildCables();  // FEA のケーブルもジョイントと同じタイミング
    // 流体粒子（Multicore。文書にあるときだけ）。シミュレート中の系の作り直しが
    // もう作っていれば足さない（上の注記）。
    if (!physics_.hasFluid()) buildFluid();
    physics_.wakeAll();
    runModalAnalysis();  // <option modal="N"> のときだけ
}

void Scene::endSimulationRun() {
    // 止める = 設計状態へ巻き戻す。拘束を先に外さないと、置き直した
    // 姿勢と食い違ったまま次のステップで暴れる。
    removeAllCables();
    physics_.removeAllJoints();
    jointPhysIds_.clear();
    updateJointStats();  // 計測値も空に（破断表示を消す）
    updateContactStats(false);
    // 流体粒子は系に残る（外せない）が、もう写さない = 描画は文書の配置に戻る。
    // 次の開始で系ごと作り直す。
    fluidLive_ = false;
    restoreAuthoredPoses();
    std::lock_guard<std::mutex> lk(poseMutex_);
    modalHz_.clear();
}

void Scene::enterMode(ed::AppMode target) {
    if (target == editor_.mode()) return;
    resetSolid();
    // 筆のストロークはエディタだけのもの。途中で切り替えたら、そこまでを
    // 1 段として積み、当たり判定を張り直してから移る。
    endTerrainStroke();
    // 切り替えのフェードの途中なら捨てる（止めたら暗転なしで戻る・始めたらまっさら）。
    cancelSceneTransition();
    // どちら向きの遷移でもイベントの実行状態は捨てる: 開始はまっさらから
    // （タイマー・発火カウントのリセット）、停止は実行時の上書き（色・
    // ライト・固定）を設計値へ戻すため。
    resetGraphRuntime();
    bool restored = false;  // イベントで切り替えたシーンから戻した
    if (target == ed::AppMode::Simulate) {
        switchReturn_.reset();  // 新しい走行 = 前の走行の戻り先は要らない
        beginSimulationRun();
    } else {
        // イベントでシーンを切り替えていたら、切り替える前のシーンへ戻す（Unity の
        // Play モードを止めたのと同じ）。読込はシミュレート中のまま行うのでジョイントを
        // 張るが、すぐ下の endSimulationRun が外す。
        restored = restoreSwitchedScene();
        endSimulationRun();
    }
    snapshot();
    editor_.setMode(target);
    // ライト / カメラの編集はエディタモード専用なので、シミュレートに入る
    // ときは選択も畳む（アイコンも消えるため、選択だけ残ると分かりにくい）。
    if (target == ed::AppMode::Simulate) {
        editor_.clearSel();
        editor_.setPrefabEditObject(-1);  // プレハブ編集はエディタの仕事
        editor_.setNodeBeamEditObject(-1);  // 構造編集も
    }
    editor_.setStatus(target == ed::AppMode::Simulate ? "シミュレート開始"
                      : restored ? "エディタに戻りました（切り替える前のシーン " +
                                       sceneLabel(editor_.sceneFile()) + " へ戻しました）"
                                 : "エディタに戻りました");
    LOGI("editor", "mode -> %s", ed::modeName(target));
}

// 名前からメッシュアセット番号を引く（-1 = 無い）。
int Scene::meshIndexFor(const std::string& name) const {
    if (name.empty()) return -1;
    for (std::size_t i = 0; i < meshes_.size(); ++i) {
        if (meshes_[i].desc.name == name) return int(i);
    }
    return -1;
}

// メッシュの凸包。最初に使うときに読み込む（ファイル IO と cgltf の CPU
// 処理だけなので PHYSICS スレッドでよい - Filament は触らない）。読めなければ
// nullptr = 呼び出し側が球へ倒す。
const std::vector<ChVector3d>* Scene::meshHull(int meshIndex) {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) {
        return nullptr;
    }
    MeshAsset& m = meshes_[std::size_t(meshIndex)];
    if (!m.hullTried) {
        m.hullTried = true;
        m.hull =
            wizengine::loadCollisionPoints(m.desc.file, float(m.desc.scale));
        if (m.hull.empty()) {
            LOGW("scene",
                 "mesh '%s' (%s): convex hull unavailable - bodies fall back "
                 "to spheres",
                 m.desc.name.c_str(), m.desc.file.c_str());
        }
    }
    return m.hull.empty() ? nullptr : &m.hull;
}

// 当たり判定の点の外接箱（空気抵抗用）。凸包と元の三角形の外接箱は同じなので、
// どちらか読み込み済みの方から 1 回だけ出す（Trimesh なら三角形 = 凸包を読み直さない）。
bool Scene::meshHalfExtents(int meshIndex, bool trimesh, ed::Vec3d& half) {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) return false;
    MeshAsset& m = meshes_[std::size_t(meshIndex)];
    if (!m.boundsDone) {
        m.boundsDone = true;
        const std::vector<ChVector3d>* pts = nullptr;
        if (trimesh) {
            if (const auto* tm = meshTrimesh(meshIndex)) pts = &tm->vertices;
        }
        if (!pts || pts->empty()) pts = meshHull(meshIndex);
        if (pts && !pts->empty()) {
            ChVector3d lo = pts->front(), hi = pts->front();
            for (const ChVector3d& p : *pts) {
                lo = ChVector3d(std::min(lo.x(), p.x()), std::min(lo.y(), p.y()),
                                std::min(lo.z(), p.z()));
                hi = ChVector3d(std::max(hi.x(), p.x()), std::max(hi.y(), p.y()),
                                std::max(hi.z(), p.z()));
            }
            m.boundsHalf = ed::Vec3d{0.5 * (hi.x() - lo.x()), 0.5 * (hi.y() - lo.y()),
                                     0.5 * (hi.z() - lo.z())};
        }
    }
    half = m.boundsHalf;
    return half.x > 0.0 || half.y > 0.0 || half.z > 0.0;
}

// メッシュの三角形（collision="trimesh"）。凸包と同じく最初に使うときに読む。
const wizengine::CollisionTriangles* Scene::meshTrimesh(int meshIndex) {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) {
        return nullptr;
    }
    MeshAsset& m = meshes_[std::size_t(meshIndex)];
    if (!m.trimeshTried) {
        m.trimeshTried = true;
        m.trimesh = wizengine::loadCollisionTriangles(m.desc.file, m.desc.scale);
        if (m.trimesh.triangles.empty()) {
            LOGW("scene",
                 "mesh '%s' (%s): triangle mesh unavailable - bodies fall back "
                 "to the convex hull",
                 m.desc.name.c_str(), m.desc.file.c_str());
        }
    }
    return m.trimesh.triangles.empty() ? nullptr : &m.trimesh;
}

// メッシュのプリミティブごとの凸包の点（parts="true"）。凸包と同じく最初に使うときに読む。
const std::vector<std::vector<ChVector3d>>* Scene::meshParts(int meshIndex) {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) {
        return nullptr;
    }
    MeshAsset& m = meshes_[std::size_t(meshIndex)];
    if (!m.partsTried) {
        m.partsTried = true;
        m.parts = wizengine::loadCollisionParts(m.desc.file, m.desc.scale);
        if (m.parts.empty()) {
            LOGW("scene",
                 "mesh '%s' (%s): convex parts unavailable - bodies fall back "
                 "to one convex hull",
                 m.desc.name.c_str(), m.desc.file.c_str());
        }
    }
    return m.parts.empty() ? nullptr : &m.parts;
}

// RENDER スレッド（applyToRenderer のロック中）。
void Scene::syncGround() {
    if (!groundDirty_) return;
    groundDirty_ = false;
    if (!ground_.enabled) {  // 削除した地面（物理の床も無い）
        renderer_.removeGround();
        return;
    }
    wizengine::ShapeMaterial groundMat;
    groundMat.roughness = float(ground_.roughness);
    groundMat.metallic = float(ground_.metallic);
    renderer_.addGround(float(ground_.visualHalf),
                        {ground_.tint.r, ground_.tint.g, ground_.tint.b},
                        float(ground_.tile), ground_.texture, groundMat);
}

// RENDER スレッド。実体の無いライトを作り、消されたもの・作り直しが要る
// ものを片付ける。applyToRenderer からロック済みで呼ばれる。
void Scene::syncLights() {
    // イベントグラフの実行時上書き（色・強さ）は、実体へ流す直前に desc へ
    // 重ねる。desc そのものは設計値のままなので、停止時に上書きを落とせば
    // 元のライトに戻る。
    auto lightForRender = [](const LightItem& l) {
        wizengine::LightDesc r = toRendererLight(l.desc);
        if (l.hasRuntimeColor) {
            r.color = {l.runtimeColor.r, l.runtimeColor.g, l.runtimeColor.b};
        }
        if (l.hasRuntimeIntensity) r.intensity = float(l.runtimeIntensity);
        return r;
    };
    for (const std::size_t id : retiredLights_) renderer_.removeLight(id);
    retiredLights_.clear();
    for (auto& l : lights_) {
        const bool wantRelease = (!l.alive || l.rebuild) &&
                                 l.renderId != GameObject::kInvalidId;
        if (wantRelease) {
            renderer_.removeLight(l.renderId);
            l.renderId = GameObject::kInvalidId;
        }
        l.rebuild = false;
        if (!l.alive) continue;

        if (l.renderId == GameObject::kInvalidId) {
            l.renderId = renderer_.addLight(lightForRender(l));
            l.stateDirty = false;
            continue;
        }
        if (l.stateDirty) {
            const wizengine::LightDesc r = lightForRender(l);
            renderer_.updateLight(l.renderId, r.color, r.intensity,
                                  r.direction, r.position);
            l.stateDirty = false;
        }
    }
}

std::size_t Scene::meshModelId(int meshIndex) {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) {
        return GameObject::kInvalidId;
    }
    MeshAsset& m = meshes_[std::size_t(meshIndex)];
    if (m.modelId == GameObject::kInvalidId && !m.loadFailed) {
        try {
            m.modelId = renderer_.loadModel(m.desc.file);
            LOGI("scene", "mesh '%s': '%s' (loaded for a prefab part)",
                 m.desc.name.c_str(), m.desc.file.c_str());
        } catch (const wizengine::AssetError& e) {
            m.loadFailed = true;
            LOGW("scene", "mesh '%s': %s", m.desc.name.c_str(), e.what());
        }
    }
    return m.modelId;
}

double Scene::meshScale(int meshIndex) const {
    if (meshIndex < 0 || std::size_t(meshIndex) >= meshes_.size()) return 1.0;
    return meshes_[std::size_t(meshIndex)].desc.scale;
}

bool Scene::latestPose(std::size_t index, BodyTransform& out) const {
    if (index >= renderPoses_.size()) return false;
    out = renderPoses_[index];
    return true;
}

namespace {

// 姿勢の補間: 位置は線形、回転は四元数の正規化線形補間（最短経路。1 物理
// ステップぶんの回転は小さいので slerp との差は見えない）。
BodyTransform lerpPose(const BodyTransform& a, const BodyTransform& b, double t) {
    BodyTransform r;
    r.px = a.px + (b.px - a.px) * t;
    r.py = a.py + (b.py - a.py) * t;
    r.pz = a.pz + (b.pz - a.pz) * t;
    // q と -q は同じ回転。内積が負なら片方を反転して近い側を回る。
    const double dot = a.qw * b.qw + a.qx * b.qx + a.qy * b.qy + a.qz * b.qz;
    const double s = dot < 0.0 ? -1.0 : 1.0;
    r.qw = a.qw + (s * b.qw - a.qw) * t;
    r.qx = a.qx + (s * b.qx - a.qx) * t;
    r.qy = a.qy + (s * b.qy - a.qy) * t;
    r.qz = a.qz + (s * b.qz - a.qz) * t;
    const double n = std::sqrt(r.qw * r.qw + r.qx * r.qx + r.qy * r.qy + r.qz * r.qz);
    if (n > 1e-12) {
        r.qw /= n;
        r.qx /= n;
        r.qy /= n;
        r.qz /= n;
    } else {
        r = b;
    }
    return r;
}

// 点列（3 個で 1 点）の補間。数が違う（作り直した直後など）なら今回のまま。
void lerpPoints(const std::vector<std::vector<float>>& a,
                const std::vector<std::vector<float>>& b, double t,
                std::vector<std::vector<float>>& out) {
    out.resize(b.size());
    const float ft = float(t);
    for (std::size_t i = 0; i < b.size(); ++i) {
        std::vector<float>& o = out[i];
        o = b[i];
        if (i >= a.size() || a[i].size() != b[i].size()) continue;
        for (std::size_t k = 0; k < o.size(); ++k) o[k] = a[i][k] + (b[i][k] - a[i][k]) * ft;
    }
}

}  // namespace

void Scene::buildRenderFrame() {
    const double now = wizengine::steadyNowSeconds();
    const bool simulating = editor_.mode() == ed::AppMode::Simulate;
    std::lock_guard<std::mutex> lk(poseMutex_);
    renderHidden_ = latestHidden_;
    // 補間するのは「シミュレート中で、2 つのフレームの間にも、最後のフレーム
    // の後にも置き直しが無い」ときだけ。それ以外（エディタ・開始直後・
    // Reset・読込）は最新の姿勢をそのまま描く = 置き直した物が前の場所から
    // すっと動いて見えない。
    const double span = frameCur_.simTime - framePrev_.simTime;
    const bool interp = simulating && framePrev_.valid && frameCur_.valid &&
                        framePrev_.cut == frameCur_.cut &&
                        frameCur_.cut == poseCut_ && span > 1e-9;
    if (!interp) {
        renderPoses_ = latestPoses_;
        renderSoft_ = latestSoft_;
        renderCables_ = latestCables_;
        renderFluid_ = latestFluid_;
        renderFade_ = latestFade_;
        renderAlpha_ = -1.0;
        renderSimTime_ = frameCur_.valid ? frameCur_.simTime : 0.0;
        return;
    }
    // 1 パスぶん遅れて描く: 今回のフレームを公開した瞬間は前回の姿勢
    // （α = 0）、そこから 1 パスぶんの時間をかけて今回の姿勢（α = 1）へ。
    // 先読み（外挿）はしない - 次のパスが遅れたら今回の姿勢で待つ。
    // スローモーション（時間の速さ < 1）では 1 パスのシミュレーション時間を
    // 速さで割った実時間をかけて描く = 0.01 倍でもコマ送りにならない。
    double alpha = (now - frameCur_.wallTime) * frameCur_.timeScale / span;
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;
    renderAlpha_ = alpha;
    renderSimTime_ = framePrev_.simTime + alpha * span;

    const std::vector<BodyTransform>& a = framePrev_.poses;
    const std::vector<BodyTransform>& b = frameCur_.poses;
    renderPoses_.resize(b.size());
    for (std::size_t i = 0; i < b.size(); ++i) {
        renderPoses_[i] = i < a.size() ? lerpPose(a[i], b[i], alpha) : b[i];
    }
    lerpPoints(framePrev_.soft, frameCur_.soft, alpha, renderSoft_);
    lerpPoints(framePrev_.cables, frameCur_.cables, alpha, renderCables_);
    lerpPoints(framePrev_.fluid, frameCur_.fluid, alpha, renderFluid_);
    // フェードの暗さも同じ α で。色は濃い方のフレームの色（フェードの始まりと終わりは片方が
    // 暗さ 0 = 色の無いフレームなので、そちらの色を混ぜない）。
    const ScreenFade& fa = framePrev_.fade;
    const ScreenFade& fb = frameCur_.fade;
    renderFade_ = fb.level >= fa.level ? fb : fa;
    renderFade_.level = float(fa.level + (fb.level - fa.level) * alpha);
}

void Scene::snapshot(bool cut) {
    // 下書きの入れ物はメンバを使い回す（毎ステップの確保を避ける）。下で公開側と
    // swap するので、手元に残るのは 1 つ前に公開した中身 = **全部の要素を書き直す**
    // （書かない要素は空 / 0 に戻す。作り立ての入れ物と同じ中身になる）。
    std::vector<BodyTransform>& poses = snapPoses_;
    poses.clear();
    poses.reserve(boxes_.size());
    // ソフトボディの粒子位置も一緒に。オブジェクト番号で引けるように
    // 全オブジェクトぶんの外側の配列を持つ（剛体のぶんは空のまま = 確保
    // しない）。
    std::vector<std::vector<float>>& soft = snapSoft_;
    soft.resize(boxes_.size());
    // 休ませた物（約束 v22）はシミュレート中だけ描かない（世界にいない物として見せる。
    // エディタでは置き場所を直せるよう描く）。
    const bool simulatingNow = editor_.mode() == ed::AppMode::Simulate;
    std::vector<std::uint8_t>& hidden = snapHidden_;
    hidden.assign(boxes_.size(), 0);
    std::vector<BodyStat>& stats = snapStats_;
    stats.assign(boxes_.size(), BodyStat{});
    // 今キネマティックの物の印（物理の世界の印を読むだけ。/scene の kinematicNow）。
    std::vector<std::uint8_t> kin(boxes_.size(), 0);
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        const GameObject& obj = boxes_[i];
        // 消えたオブジェクトの physId は読まない: 系を作り直したあと
        // （バックエンドの切替）は番号が古い系のもので、新しい bodies_ の
        // 範囲を超えることがある（シーンを何度か読み込むと落ちた原因）。
        if (!obj.alive || obj.physId == GameObject::kInvalidId) {
            poses.push_back(BodyTransform{0, 0, 0, 1, 0, 0, 0});
            soft[i].clear();  // 使い回しの残りを捨てる
            continue;
        }
        // ソフトボディの代表番号なら、粒子群に当てはめた剛体姿勢が返る。
        poses.push_back(physics_.bodyTransform(obj.physId));
        stats[i].mass = physics_.bodyMass(obj.physId);
        stats[i].speed = physics_.bodyVelocity(obj.physId).Length();
        if (simulatingNow && !physics_.bodyEnabled(obj.physId)) hidden[i] = 1;
        if (simulatingNow && physics_.bodyKinematic(obj.physId)) kin[i] = 1;
        if (obj.alive && obj.lattice) {
            // 中身は softParticlePositions が空にしてから詰める。
            physics_.softParticlePositions(obj.physId, soft[i]);
        } else {
            soft[i].clear();  // 剛体のぶんは空（使い回しの残りを捨てる）
        }
    }
    // ケーブルの節点（シミュレート中だけ実体がある。無ければ空 = 描画側は
    // 設計値の直線を描く）。
    std::vector<std::vector<float>>& cables = snapCables_;
    cables.resize(cablePhysIds_.size());
    std::vector<double>& tension = snapTension_;
    tension.assign(cablePhysIds_.size(), 0.0);
    for (std::size_t i = 0; i < cablePhysIds_.size(); ++i) {
        if (cablePhysIds_[i] == PhysicsWorld::kInvalidId) {
            cables[i].clear();  // 使い回しの残りを捨てる
            continue;
        }
        // 中身は cableNodePositions が空にしてから詰める。
        physics_.cableNodePositions(cablePhysIds_[i], cables[i]);
        tension[i] = physics_.cableTension(cablePhysIds_[i]);
    }
    std::vector<std::vector<float>> fluidCut;
    if (fluidLive_ && cut && physics_.hasFluid()) {
        fluidCut.resize(1);
        physics_.fluidParticlePositions(fluidCut[0]);
    }
    // シーンの切り替えのフェード（このステップの暗さ。SceneSwitch.cpp）。
    ScreenFade fade;
    fade.r = sceneFade_.r;
    fade.g = sceneFade_.g;
    fade.b = sceneFade_.b;
    fade.level = float(sceneFadeLevel(simClock_));
    std::lock_guard<std::mutex> lk(poseMutex_);
    latestPoses_.swap(poses);
    latestHidden_.swap(hidden);
    latestKinematic_.swap(kin);
    latestStats_.swap(stats);
    latestPoseTime_ = simClock_ - poseTimeBase_;
    latestSoft_.swap(soft);
    latestCables_.swap(cables);
    latestFade_ = fade;
    // 流体粒子は数万個あり、物理は 1 kHz 近くで回るので、毎ステップは写さない
    // （endPhysicsPass がパスの終わりにだけ写す）。実体が無くなったら空にする
    // = 描画は文書の配置に戻る。
    if (!fluidLive_) {
        latestFluid_.clear();
    } else if (cut) {
        // 置き直し（Reset など）の直後: 一時停止中はパスの終わりが来ないので、
        // ここで写す（数万個でも、つながっていない更新は稀なので構わない）。
        latestFluid_.swap(fluidCut);
    }
    cableTension_.swap(tension);
    if (cut) ++poseCut_;
}

std::string Scene::backendNote() {
    std::lock_guard<std::mutex> lk(poseMutex_);
    return backendNote_;
}

std::vector<double> Scene::modalFrequencies() {
    std::lock_guard<std::mutex> lk(poseMutex_);
    return modalHz_;
}

// ---- バックエンドの自動切替（B）---------------------------------------------
// 1. Multicore が扱えない機能を文書が使っていれば Core。
// 2. なければ、ソフトボディがある・ボディが多い（SceneConfig.h の
//    multicoreForSoftBodies / multicoreMinBodies）なら Multicore（ビルドに
//    あれば）。
// 3. どちらでもなければ既定（SceneSystemConfig::backend）。
// 接触の解き方（nsc / smc）も系の種類なので一緒に見る。呼ぶのは物理スレッド
// （シミュレート開始・設定変更・読込・ジョイント / ケーブルの編集）。
// オブジェクトの増減では呼ばない: シミュレート中に系を作り直すと全部が設計値
// の姿勢へ戻るので、規模による切替は次のシミュレート開始で効く。

PhysicsBackend Scene::requiredBackend(ContactMethod& contact, std::string& reason) {
    const ed::SimSettings s = editor_.sim();
    contact = s.contact == "smc" ? ContactMethod::SMC : ContactMethod::NSC;
    reason.clear();

    // 0. 外部物理プラグイン: 頼まれていて使えるなら、文書の中身によらずプラグイン。持たない
    //    機能（ジョイントなど）は作られずに残る（PhysicsWorld が断る）。
    if (sys_.backend == PhysicsBackend::Plugin && wizengine::physics::physicsPluginAvailable()) {
        reason = "physics.backend = plugin";
        return PhysicsBackend::Plugin;
    }

    // 1. Core を要する機能
    std::vector<std::string> why;
    if (editor_.cableCount() > 0) why.push_back("FEA cable");
    for (const auto& j : editor_.joints()) {
        if (j.kind == ed::JointKind::Bushing) {
            why.push_back("bushing (ChLoad)");
            break;
        }
    }
    for (const auto& obj : boxes_) {
        if (obj.alive && hasBodyLoads(obj.desc)) {
            why.push_back("constant body load (ChLoad)");
            break;
        }
    }
    if (ed::solverNeedsCore(s.solver)) why.push_back("solver '" + s.solver + "'");
    if (ed::integratorNeedsCore(s.integrator)) why.push_back("integrator '" + s.integrator + "'");
    if (s.modal > 0) why.push_back("modal analysis");
    // 遊星歯車式 AT（Chrono の 1D シャフト。Multicore のデータマネージャは ChShaft を持たない）。
    if (!editor_.transmissions().empty()) why.push_back("transmission (Chrono 1D shafts)");
    // テレイン。SceneSystemConfig::terrainForcesCore。当たり判定は自前の接触
    // （CustomCollisionCallback。Multicore では PhysicsWorld が張らない）。
    if (sys_.terrainForcesCore && terrainLoaded()) {
        why.push_back("terrain (custom contact; Multicore untested)");
    }
    // 流体粒子（<fluid>）は Multicore 専用。Core 専用の機能と同じシーンには置けない
    // ので、そのときは Core を選び、流体は作らない（buildFluid が理由を出す）。
    bool wantsFluid = false;
    if (editor_.hasFluid()) {
        const ed::FluidDesc f = editor_.fluid();
        wantsFluid = f.enabled && !f.blocks.empty();
    }
    if (!why.empty()) {
        for (std::size_t i = 0; i < why.size(); ++i) reason += (i ? ", " : "") + why[i];
        if (wantsFluid) reason += " - fluid particles are off (they need multicore)";
        return PhysicsBackend::Core;
    }
    if (wantsFluid && multicoreAvailable()) {
        reason = "fluid particles";
        return PhysicsBackend::Multicore;
    }

    // 2. 規模: ソフトボディ（粒子 = 剛体の集まり）か大量の剛体なら Multicore
    if (multicoreAvailable()) {
        std::size_t rigid = 0;
        std::size_t particles = 0;
        int softs = 0;
        for (const auto& obj : boxes_) {
            if (!obj.alive) continue;
            if (obj.lattice) {
                ++softs;
                particles += obj.lattice->particleCount();
            } else if (obj.desc.hasSoft) {
                // 実体がまだ無い（エディタで切り替えた直後）: 設計値から見積もる
                ++softs;
                const std::size_t n = std::size_t(std::max(2, obj.desc.soft.resolution));
                particles += n * n * n;
            } else {
                ++rigid;
            }
            rigid += obj.childPhysIds.size();  // 固定の持ち主の collide 部品
        }
        const std::size_t total = rigid + particles;
        if (sys_.multicoreForSoftBodies && softs > 0) {
            reason = std::to_string(softs) + " soft " + (softs == 1 ? "body" : "bodies") + ", " +
                     std::to_string(particles) + " particles";
            return PhysicsBackend::Multicore;
        }
        if (sys_.multicoreMinBodies > 0 &&
            total >= std::size_t(sys_.multicoreMinBodies)) {
            reason = std::to_string(total) + " bodies (>= " +
                     std::to_string(sys_.multicoreMinBodies) + ")";
            return PhysicsBackend::Multicore;
        }
    }

    // 3. 既定
    PhysicsBackend want = sys_.backend;
    if ((want == PhysicsBackend::Multicore && !multicoreAvailable()) ||
        want == PhysicsBackend::Plugin) {
        want = PhysicsBackend::Core;  // ビルドに無い（PhysicsWorld も Core に落とす）
    }
    return want;
}

bool Scene::syncBackend() {
    ContactMethod contact;
    std::string reason;
    const PhysicsBackend want = requiredBackend(contact, reason);
    const bool same = want == physics_.backend() && contact == physics_.contactMethod();
    std::string note = std::string(physics_.backendName()) + " / " + physics_.contactName();
    if (!same) {
        LOGI("scene", "switching physics: %s/%s -> %s/%s%s%s", physics_.backendName(),
             physics_.contactName(), backendLabel(want),
             contact == ContactMethod::SMC ? "smc" : "nsc", reason.empty() ? "" : " because: ",
             reason.c_str());
        rebuildPhysicsWorld(want, contact);
        note = std::string(physics_.backendName()) + " / " + physics_.contactName();
        editor_.setStatus(std::string("物理を切り替えました: ") + note +
                          (reason.empty() ? "" : "（" + reason + "）"));
    }
    if (!reason.empty()) note += " (" + reason + ")";
    std::lock_guard<std::mutex> lk(poseMutex_);
    backendNote_ = note;
    return !same;
}

void Scene::rebuildPhysicsWorld(PhysicsBackend backend, ContactMethod contact,
                                bool restartRun) {
    const bool simulating = editor_.mode() == ed::AppMode::Simulate && restartRun;
    // 古い系のものは全部無効になる。番号を先に捨てる（作り直しで
    // disableBody を呼ばせない）。
    removeAllCables();
    physics_.removeAllJoints();
    jointPhysIds_.clear();
    fluidLive_ = false;  // 流体粒子は古い系と一緒に消える
    physics_.recreate(backend, contact);
    configurePhysicsDefaults();
    applySimSettings();
    envelopeStale_ = false;  // この先で作る物は全部いまのエンベロープ
    groundPhysId_ = GameObject::kInvalidId;
    rebuildGroundBody();
    // テレインも地面と同じく組み直す（古い系の番号は捨てる。高さ格子は
    // 系とは無関係なのでそのまま使う）。recreate がゴーストも自前の接触も
    // 捨てているので、必ず張り直す。
    // 順序: 全ボディの後 - 形の記録（proxy）は PhysicsWorld の add* が
    // 書き、接触の収集は毎ステップ全ボディを見るのでどちらの順でも当たるが、
    // 後に置くと setTerrain の LOGI（proxy を持つボディの数）が実数になり、
    // 安全網で粗く当たる物の警告も実体を見て出せる。
    terrainPhysId_ = PhysicsWorld::kInvalidId;
    forgetScatterBody();  // 幹のボディも古い系のもの
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        GameObject& obj = boxes_[i];
        // 消えたオブジェクトも番号は捨てる（古い系の番号を持ったままだと、
        // どこかで bodies_ を引いたときに範囲外になる）。
        {
            std::lock_guard<std::mutex> lk(objectsMutex_);
            obj.physId = GameObject::kInvalidId;
            obj.childPhysIds.clear();
            obj.physDirty = obj.alive;
        }
        if (obj.alive) rebuildBody(i);
    }
    rebuildTerrainBody();
    rebuildScatterBody();  // テレインの後（接触の報告をテレインの番号に寄せる）
    if (simulating) {
        restoreAuthoredPoses();
        buildJoints();
        buildCables();
        buildFluid();
        physics_.wakeAll();
    } else {
        updateJointStats();
        updateContactStats(false);  // 作り直しで番号が変わるので古い接触は捨てる
    }
    snapshot();
}

// ---- 読込・全消しの後片付け（消えた物の席を外す）----------------------------

void Scene::compactObjects() {
    for (const GameObject& o : boxes_) {
        if (o.alive) return;  // 生きている物の番号は動かせない
    }
    {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        for (const GameObject& o : boxes_) {
            if (o.renderId != GameObject::kInvalidId) {
                retiredShapes_.emplace_back(o.renderId, o.modelDraw);
            }
        }
        boxes_.clear();
        solid_ = {};
        ++objectsEpoch_;
    }
    for (auto& c : components_) c->onObjectsCleared(*this);
    // 物理の名簿も空にする（Core は消えたボディを系から外しているが、名簿には番号を
    // 詰めないために残している）。地面・テレインは組み直す。シミュレート中でも
    // ジョイント・ケーブル・流体はここでは張らない（読込の後半が文書のぶんを張る）。
    rebuildPhysicsWorld(physics_.backend(), physics_.contactMethod(), false);
}

void Scene::compactLights() {
    std::lock_guard<std::mutex> lk(objectsMutex_);
    for (const LightItem& l : lights_) {
        if (l.alive) return;
    }
    for (const LightItem& l : lights_) {
        if (l.renderId != GameObject::kInvalidId) retiredLights_.push_back(l.renderId);
    }
    lights_.clear();
}

// ---- ケーブル（FEA）--------------------------------------------------------

void Scene::buildCables() {
    physics_.removeAllCables();
    const auto cables = editor_.cables();
    cablePhysIds_.assign(cables.size(), PhysicsWorld::kInvalidId);
    if (cables.empty()) return;
    std::size_t made = 0;
    for (std::size_t i = 0; i < cables.size(); ++i) {
        const ed::CableDesc& c = cables[i];
        CableSpec spec = toCableSpec(c);
        bool ok = true;
        // 留め先のボディの「外接半径 + 節点の半径 + 余裕」。この内側の節点は
        // 接触させない（ケーブルが自分の留め先を弾かないように）。
        auto clearRadius = [&](int body) {
            if (body < 0 || std::size_t(body) >= boxes_.size()) return 0.0;
            const ed::BodyDesc& d = boxes_[std::size_t(body)].desc;
            double r = 0.0;
            if (d.collision == ed::ShapeKind::Sphere || d.collision == ed::ShapeKind::Model ||
                d.collision == ed::ShapeKind::Trimesh) {
                r = d.size.x * 0.5;
            } else {
                r = 0.5 * std::sqrt(d.size.x * d.size.x + d.size.y * d.size.y +
                                    d.size.z * d.size.z);
            }
            return r + c.diameter * 0.5 + 0.02;
        };
        auto endBody = [&](int body, CableSpec::End end, std::size_t& out, double& clear) {
            if (end != CableSpec::End::Body) return;
            out = jointBodyId(body);
            if (out == GameObject::kInvalidId) ok = false;
            clear = clearRadius(body);
        };
        endBody(c.bodyA, spec.endA, spec.bodyA, spec.clearA);
        endBody(c.bodyB, spec.endB, spec.bodyB, spec.clearB);
        if (!ok) {
            LOGW("editor", "cable '%s': endpoint is gone - skipped", c.name.c_str());
            continue;
        }
        cablePhysIds_[i] = physics_.addCable(spec);
        if (cablePhysIds_[i] != PhysicsWorld::kInvalidId) ++made;
    }
    LOGI("editor", "cables: %zu / %zu created", made, cables.size());
}

void Scene::removeAllCables() {
    physics_.removeAllCables();
    cablePhysIds_.clear();
}

void Scene::runModalAnalysis() {
    const int count = editor_.sim().modal;
    std::vector<double> hz;
    if (count > 0) {
        std::string why;
        if (physics_.modalFrequencies(count, hz, why)) {
            std::string list;
            for (const double f : hz) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%s%.3f", list.empty() ? "" : ", ", f);
                list += buf;
            }
            LOGI("scene", "modal analysis: %zu frequencies (Hz): %s", hz.size(), list.c_str());
            editor_.setStatus("モーダル解析: " + std::to_string(hz.size()) + " 本");
        } else {
            LOGW("scene", "modal analysis failed: %s", why.c_str());
            editor_.setStatus("モーダル解析ができません: " + why);
        }
    }
    std::lock_guard<std::mutex> lk(poseMutex_);
    modalHz_ = hz;
}

// RENDER スレッド。ケーブルは節点を結ぶ円柱の連なり（ShapeMesh::Cylinder =
// 軸 X の単位円柱）。シミュレート中は節点のスナップショット、エディタ中は
// 設計値の直線。applyToRenderer のロック中に呼ぶ（editor_.cables() は
// objects → editor の順で問題ない）。
void Scene::syncCables() {
    using filament::math::float3;
    using filament::math::mat4f;
    // 設計値は一覧の版が変わったフレームだけ写す（毎フレームの写しを省く）。
    editor_.cablesIfChanged(renderCablesVersion_, renderCableDescs_);
    const std::vector<ed::CableDesc>& cables = renderCableDescs_;
    // このフレームに描く節点（buildRenderFrame が補間したもの）。
    const std::vector<std::vector<float>>& pts = renderCables_;
    auto release = [&](CableRender& r) {
        for (const std::size_t id : r.renderIds) renderer_.removeShape(id);
        r.renderIds.clear();
        r.colorSet = false;
    };
    for (std::size_t i = cables.size(); i < cableRender_.size(); ++i) release(cableRender_[i]);
    cableRender_.resize(cables.size());

    std::vector<float> line;
    for (std::size_t i = 0; i < cables.size(); ++i) {
        const ed::CableDesc& c = cables[i];
        CableRender& r = cableRender_[i];
        const std::size_t n = std::size_t(std::max(2, c.segments));
        if (r.renderIds.size() != n) {
            release(r);
            for (std::size_t k = 0; k < n; ++k) {
                r.renderIds.push_back(renderer_.addShape(wizengine::ShapeMesh::Cylinder));
            }
        }
        if (!r.colorSet || r.color.r != c.color.r || r.color.g != c.color.g ||
            r.color.b != c.color.b) {
            for (const std::size_t id : r.renderIds) {
                renderer_.setShapeColor(id, {c.color.r, c.color.g, c.color.b});
                renderer_.setShapeMaterial(id, wizengine::toRendererMaterial(ed::MaterialDesc{}));
            }
            r.color = c.color;
            r.colorSet = true;
        }
        // 節点: スナップショットがあればそれ、無ければ設計値の直線。
        const float* p = nullptr;
        if (i < pts.size() && pts[i].size() == (n + 1) * 3) {
            p = pts[i].data();
        } else {
            line.resize((n + 1) * 3);
            for (std::size_t k = 0; k <= n; ++k) {
                const double t = double(k) / double(n);
                line[k * 3 + 0] = float(c.anchorA.x + (c.anchorB.x - c.anchorA.x) * t);
                line[k * 3 + 1] = float(c.anchorA.y + (c.anchorB.y - c.anchorA.y) * t);
                line[k * 3 + 2] = float(c.anchorA.z + (c.anchorB.z - c.anchorA.z) * t);
            }
            p = line.data();
        }
        for (std::size_t k = 0; k < n; ++k) {
            const Eigen::Vector3d a(p[k * 3], p[k * 3 + 1], p[k * 3 + 2]);
            const Eigen::Vector3d b(p[k * 3 + 3], p[k * 3 + 4], p[k * 3 + 5]);
            const Eigen::Vector3d d = b - a;
            const double len = d.norm();
            if (!(len > 1e-6)) continue;
            // 単位円柱の X 軸を節点の向きへ。
            const Eigen::Quaterniond q =
                Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitX(), d);
            const Eigen::Vector3d mid = (a + b) * 0.5;
            const BodyTransform t{mid.x(), mid.y(), mid.z(), q.w(), q.x(), q.y(), q.z()};
            const mat4f m = toFilament(t) * mat4f::scaling(float3{float(len * 1.02),
                                                                  float(c.diameter),
                                                                  float(c.diameter)});
            renderer_.setBoxTransform(r.renderIds[k], m);
        }
    }
}

// RENDER スレッド。まだ実体の無いオブジェクトのレンダラブルを作り、消された
// もの・形が変わったものを片付ける。applyToRenderer からロック済みで呼ばれる。
void Scene::syncRenderables() {
    // 一覧から外した物（compactObjects）の実体。
    for (const auto& r : retiredShapes_) {
        if (r.second) {
            renderer_.releaseModelInstance(r.first);
        } else {
            renderer_.removeShape(r.first);
        }
    }
    retiredShapes_.clear();
    for (auto& obj : boxes_) {
        // 消えた物 / 作り直しが要る物の後始末。
        const bool wantRelease =
            !obj.alive || (obj.renderDirty && obj.renderId != GameObject::kInvalidId);
        if (wantRelease && obj.renderId != GameObject::kInvalidId) {
            if (obj.modelDraw) {
                // glTF の実体は 1 個だけ壊せないので、隠して空き番号にする
                // （同じモデルの次のオブジェクトが再利用する）。
                renderer_.releaseModelInstance(obj.renderId);
            } else {
                renderer_.removeShape(obj.renderId);
            }
            obj.renderId = GameObject::kInvalidId;
            obj.modelDraw = false;
        }
        obj.renderDirty = false;
        if (!obj.alive) continue;
        // geom の無いボディ（プレハブの部品だけ）は自分の実体を持たない。
        // 部品は PrefabComponent が描く。
        if (obj.desc.shape == ed::ShapeKind::None && !obj.lattice) continue;

        if (obj.renderId == GameObject::kInvalidId) {
            // ソフトボディ: 表面粒子を結んだ変形メッシュ（頂点は毎フレーム
            // applyToRenderer が粒子のスナップショットから組む）。形状
            // スロットの 1 つなので色・ハイライトは組み込み形状と同じ口。
            if (obj.lattice) {
                obj.renderId = renderer_.addSoftShape(obj.lattice->surface.size(),
                                                      obj.lattice->indices);
                obj.modelDraw = false;
            }
            // メッシュ指定があればモデルの実体を作る。原型はここで最初に
            // 使うときに読み込む（Filament を触れるのはこのスレッドだけ）。
            // 読めないファイルはシーンを止めず、組み込みの球で描いて警告に
            // 留める - 起動時の一括検証と違い、実行中のシーン読込から来る
            // ため（文書の他の部分は生かす）。
            if (obj.renderId == GameObject::kInvalidId &&
                obj.desc.shape == ed::ShapeKind::Model && obj.meshIndex >= 0 &&
                std::size_t(obj.meshIndex) < meshes_.size()) {
                MeshAsset& m = meshes_[std::size_t(obj.meshIndex)];
                if (m.modelId == GameObject::kInvalidId && !m.loadFailed) {
                    try {
                        m.modelId = renderer_.loadModel(m.desc.file);
                        const float raw = renderer_.modelSize(m.modelId);
                        LOGI("scene",
                             "mesh '%s': '%s' (model size %.4f -> %.4f m at "
                             "scale %.3f)",
                             m.desc.name.c_str(), m.desc.file.c_str(), raw,
                             raw * float(m.desc.scale), float(m.desc.scale));
                    } catch (const wizengine::AssetError& e) {
                        m.loadFailed = true;
                        LOGW("scene", "mesh '%s': %s", m.desc.name.c_str(),
                             e.what());
                    }
                }
                if (m.modelId != GameObject::kInvalidId) {
                    obj.renderId = renderer_.addModelInstance(m.modelId);
                    obj.modelDraw = obj.renderId != GameObject::kInvalidId;
                }
            }
            if (obj.renderId == GameObject::kInvalidId) {
                // 組み込みメッシュ（Box / Sphere。読めないモデルも球で代役）。
                obj.renderId = renderer_.addShape(
                    obj.desc.shape == ed::ShapeKind::Box
                        ? wizengine::ShapeMesh::Box
                        : wizengine::ShapeMesh::Sphere);
                obj.modelDraw = false;
            }
            obj.colorDirty = true;
        }
        if (obj.colorDirty && !obj.modelDraw) {
            // イベントグラフ（SetColor）の実行時上書きがあればそちらを描く。
            // 設計値は desc.color のままなので、停止時に落とせば元へ戻る。
            const ed::Color3& c =
                obj.hasRuntimeColor ? obj.runtimeColor : obj.desc.color;
            renderer_.setShapeColor(obj.renderId, {c.r, c.g, c.b});
            // 材質（PBR）は色と同じ印で流す。イベントで色だけ変わったとき
            // に材質を送り直しても、同じ値を入れ直すだけで害は無い。
            renderer_.setShapeMaterial(obj.renderId,
                                       wizengine::toRendererMaterial(obj.desc.material));
            obj.colorDirty = false;
        }
    }
}

// イベントのカメラのアクション（CameraLookAt / Behind / Orbit）の注文を、
// このフレームに描く姿勢でカメラへ当てる。RENDER スレッド、objectsMutex_ を
// 持った applyToRenderer の中から呼ぶ（boxes_ を読むため）。注文の途切れた
// 項目はその場で手放し（マウスで動かせる）、シミュレートを止めた・Reset
// した（generation が変わった）ら掛かる前の視点へ戻す。
void Scene::updateCameraRigs(const std::vector<BodyTransform>& poses,
                             const std::vector<CameraRig>& rigs,
                             std::uint64_t generation) {
    if (rigState_.size() < cameras_.size()) rigState_.resize(cameras_.size());
    const double now = wizengine::steadyNowSeconds();
    const bool simulating = editor_.mode() == ed::AppMode::Simulate;
    auto objectPose = [&](int index, const BodyTransform*& out) {
        if (index < 0 || std::size_t(index) >= boxes_.size() ||
            std::size_t(index) >= poses.size() || !boxes_[std::size_t(index)].alive) {
            return false;
        }
        out = &poses[std::size_t(index)];
        return true;
    };
    // 注文の保持時間は実時間で数えるので、スローモーションでは速さで割って
    // 伸ばす（0.01 倍の 30 Hz では注文が 3.3 秒に 1 回しか来ない）。
    // 速送り（1 より速い）では実時間の保持を縮めない（描画のフレームの間に注文が切れて揺れるため）。
    const double hold = ed::kCameraHoldSeconds / std::max(0.01, std::min(1.0, timeScale()));
    auto fresh = [now, hold](double stamp) {
        return stamp >= 0.0 && now - stamp <= hold;
    };

    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        CameraObject& cam = *cameras_[i];
        CameraRigState& st = rigState_[i];
        // XR カメラはイベントのカメラのアクションを受けない（一人称の視点を
        // スクリプトが奪うと酔う。移動は組み込みのリグ = updateXrRigs）。
        if (cam.isXr()) {
            st.engaged = false;
            continue;
        }
        double dt = now - st.lastTime;
        st.lastTime = now;
        if (dt < 0.0 || dt > 0.25) dt = 0.0;  // 久しぶりのフレームで飛ばない

        // 止めた・Reset した: 掛かる前の視点へ戻す。
        if (st.engaged && (!simulating || st.generation != generation)) {
            cam.setPose(st.azimuth, st.elevation, st.radius);
            cam.setTarget(st.tx, st.ty, st.tz);
            st.engaged = false;
            st.behindObject = -1;
        }
        if (!simulating || i >= rigs.size()) continue;
        const CameraRig& rig = rigs[i];
        const BodyTransform* look = nullptr;
        const BodyTransform* behind = nullptr;
        const bool doLook = fresh(rig.lookStamp) && objectPose(rig.lookObject, look);
        const bool doBehind =
            fresh(rig.behindStamp) && objectPose(rig.behindObject, behind);
        const bool doOrbit = fresh(rig.orbitStamp);
        if (!doBehind) st.behindObject = -1;
        if (!doLook && !doBehind && !doOrbit) continue;  // 何も注文が無い

        if (!st.engaged) {
            // 掛かる前の視点を覚えておく（止めたらここへ戻す）。
            st.azimuth = cam.azimuth();
            st.elevation = cam.elevation();
            st.radius = cam.radius();
            const filament::math::double3 t = cam.target();
            st.tx = t.x;
            st.ty = t.y;
            st.tz = t.z;
            st.engaged = true;
            st.generation = generation;
        }

        double azim = cam.azimuth();
        if (doBehind) {
            // 後ろ = ボディの +Z をワールドへ回したもの = 回転行列の 3 列目
            // （車両の前は -Z）。CameraObject の視点は 注視点 + r (cos e sin a,
            // sin e, cos e cos a) なので、その水平成分が後ろを向く a を選ぶ。
            const BodyTransform& p = *behind;
            const double bx = 2.0 * (p.qx * p.qz + p.qw * p.qy);
            const double bz = 1.0 - 2.0 * (p.qx * p.qx + p.qy * p.qy);
            if (bx * bx + bz * bz > 0.01) {  // 立った・裏返ったときは保つ
                const double goal = std::atan2(bx, bz) + rig.behindAngleDeg * kDegToRad;
                double d = std::remainder(goal - azim, 2.0 * scenemath::kPi);
                // 別の物の後ろへ回り始めたときは、なまさずに一度で回り込む。
                const bool snap = st.behindObject != rig.behindObject;
                if (!snap && rig.behindSmooth > 0.0) {
                    d *= 1.0 - std::exp(-dt / rig.behindSmooth);
                }
                azim += d;
            }
            st.behindObject = rig.behindObject;
        }
        double elev = cam.elevation();
        double radius = cam.radius();
        if (doOrbit) {
            if (rig.elevationDeg > 0.0) elev = rig.elevationDeg * kDegToRad;
            if (rig.distance > 0.0) radius = rig.distance;
        }
        cam.setPose(azim, elev, radius);
        if (doLook) {
            cam.setTarget(look->px, look->py + rig.lookHeight, look->pz);
        }
    }
}

void Scene::applyToRenderer() {
    // オブジェクト一覧を触るあいだはロックしたまま。この中から呼ばれる
    // onRender も同じ一覧を読むので、個々のアクセサはロックを取らない。
    std::unique_lock<std::mutex> lk(objectsMutex_);
    // このフレームに描く姿勢を最初に決める。onRender（プレハブの飾り・車輪）
    // もケーブルもカメラ追従も、全部この 1 組を見る = 部品ごとに別の物理
    // ステップの姿勢を描いてずれることが無い。
    buildRenderFrame();
    // UI の板の付け先（<canvas body>）の姿勢を、このフレームに描く姿勢から引く（この後の
    // onRenderUnlocked で板を置く UiRenderComponent と、当たりの判定が読む）。
    refreshCanvasAnchors();
    // シーンの切り替えのフェード（全ビューの一番上に 1 色を重ねる。値が変わらなければ
    // Renderer は何もしない）。
    renderer_.setScreenFade(renderFade_.r, renderFade_.g, renderFade_.b, renderFade_.level);
    syncRenderables();
    syncLights();
    syncGround();

    for (auto& c : components_) c->onRender(*this);
    syncCables();  // FEA のケーブル（円柱の連なり）

    const std::vector<BodyTransform>& poses = renderPoses_;
    const std::vector<std::vector<float>>& softPts = renderSoft_;
    std::vector<JointStat> jstats;
    std::vector<CameraRig> rigs;
    std::uint64_t rigGeneration = 0;
    {
        std::lock_guard<std::mutex> pl(poseMutex_);
        jstats = jointStats_;
        rigs = cameraRigs_;
        rigGeneration = rigGeneration_;
    }
    // イベントのカメラのアクションはこのフレームで描く姿勢から当てる（main は
    // この後で各カメラをビューへ当てる）。
    updateCameraRigs(poses, rigs, rigGeneration);
    // XR カメラ（一人称のリグ）の移動も同じ姿勢で（載っている物・足場）。SceneXr.cpp。
    updateXrRigs(poses, rigGeneration);

    // The cube/sphere meshes are unit-sized; scale them to the object's size
    // when placing. A model gets its own tuning factor instead (the mesh is
    // whatever the artist exported).
    const std::size_t n = std::min(poses.size(), boxes_.size());
    for (std::size_t k = 0; k < n; ++k) {
        GameObject& obj = boxes_[k];
        if (!obj.alive || obj.renderId == GameObject::kInvalidId) continue;
        const ed::BodyDesc& d = obj.desc;
        if (obj.lattice) {
            // ソフトボディ: 粒子のスナップショットから表面を組んで、頂点を
            // ワールド座標のまま流す（姿勢行列は使わない）。スナップショット
            // がまだ無い（作った直後）フレームは前回の頂点のまま。
            if (k < softPts.size() &&
                softPts[k].size() == obj.lattice->particleCount() * 3) {
                wizengine::softlattice::buildSurface(*obj.lattice, softPts[k].data(),
                                                     softVerts_, softNormals_);
                renderer_.setSoftShapeVertices(obj.renderId, softVerts_.data(),
                                               softNormals_.data(),
                                               obj.lattice->surface.size());
            }
            continue;
        }
        filament::math::float3 s;
        if (obj.modelDraw) {
            // モデルの見た目の大きさは <mesh scale>（アセット単位 → m）。
            // 当たり判定の寸法（desc.size）とは独立。
            const float sc =
                (obj.meshIndex >= 0 &&
                 std::size_t(obj.meshIndex) < meshes_.size())
                    ? float(meshes_[std::size_t(obj.meshIndex)].desc.scale)
                    : 1.0f;
            // 制御器で当たりの形の倍率を変えた三角メッシュ（約束 v45）は見た目も同じ倍率で描く。
            s = filament::math::float3{sc * obj.meshScale};
        } else if (d.shape == ed::ShapeKind::Sphere) {
            s = filament::math::float3{float(d.size.x)};
        } else {
            s = filament::math::float3{float(d.size.x), float(d.size.y),
                                       float(d.size.z)};
        }
        // 休ませた物（約束 v22）はごく小さく描く = 見えない（0 は法線の行列が作れないので避ける）。
        if (k < renderHidden_.size() && renderHidden_[k]) s = filament::math::float3{1e-6f};
        auto m = toFilament(poses[k]) * filament::math::mat4f::scaling(s);
        if (obj.modelDraw) {
            // 凸包で当たる物: ボディの原点は凸包の体積重心（Chrono が寄せる）
            // なので、モデルの原点をそのぶん戻して、見た目と当たり判定を
            // 重ねる（hullCenter はボディ座標の m。scale の前に掛ける）。
            const ed::Vec3d& c = obj.hullCenter;
            if (c.x != 0.0 || c.y != 0.0 || c.z != 0.0) {
                const float ms = obj.meshScale;
                m = toFilament(poses[k]) *
                    filament::math::mat4f::translation(filament::math::float3{
                        float(-c.x) * ms, float(-c.y) * ms, float(-c.z) * ms}) *
                    filament::math::mat4f::scaling(s);
            }
            renderer_.setModelInstanceTransform(obj.renderId, m);
        } else {
            renderer_.setBoxTransform(obj.renderId, m);
        }
    }

    syncSolid();
    // ---- ジョイントの線 --------------------------------------------------
    // エディタでは A→アンカー→B の 2 本（どこを軸にしたかが見える）、
    // シミュレート中は A→B の 1 本（拘束が今どこを結んでいるかが見える）。
    // 設計値は一覧の版が変わったフレームだけ写す（毎フレームの写しを省く）。
    editor_.jointsIfChanged(renderJointsVersion_, renderJoints_);
    const std::vector<ed::JointDesc>& joints = renderJoints_;
    const bool editing = editor_.isEditor();
    // World タブの「ジョイント線」（シーンに保存）。config.json で禁じた起動では常に描かない。
    const bool showJointLines = jointLinesAllowed_ && editor_.gizmo().marks.jointLines;
    // 縄（rope）は点列の区間ごとに 1 本（2 本より多ければ後ろへ足す）。
    std::size_t extraLines = 0;
    for (const auto& j : joints) {
        if (j.kind == ed::JointKind::Rope && j.points.size() > 3) extraLines += j.points.size() - 3;
    }
    renderer_.setJointLineCount(joints.size() * 2 + extraLines);
    std::size_t extraNext = joints.size() * 2;
    auto endpoint = [&](int body, const ed::Vec3d& anchor,
                        filament::math::float3& out) {
        if (body < 0) {  // 地面: アンカーの真下
            out = {float(anchor.x), 0.0f, float(anchor.z)};
            return true;
        }
        const std::size_t i = std::size_t(body);
        if (i >= n || !boxes_[i].alive) return false;
        out = {float(poses[i].px), float(poses[i].py), float(poses[i].pz)};
        return true;
    };
    for (std::size_t i = 0; i < joints.size(); ++i) {
        const ed::JointDesc& j = joints[i];
        // 片方が見つからないと && で右側が評価されないので、初期値を入れておく
        // （見えない線に渡すだけとはいえ、未初期化の値は流さない）。
        filament::math::float3 pa{0.0f}, pb{0.0f};
        const bool ok = endpoint(j.bodyA, j.anchor, pa) &&
                        endpoint(j.bodyB, j.anchor, pb);
        const filament::math::float3 col = jointColor(j.kind);
        const filament::math::float3 anchor{float(j.anchor.x),
                                            float(j.anchor.y),
                                            float(j.anchor.z)};
        // 破断した拘束は線を消す（外れたことが見える）。
        // 外している拘束（実行中の joint:<名前>.enabled など）も同じく消す。
        const bool broken = i < jstats.size() && (jstats[i].broken || !jstats[i].enabled);
        if (j.kind == ed::JointKind::Rope) {
            // 縄: 点列を順に結ぶ。世界の点はその場所、ボディの点はそのボディの中心で近似する
            // （アイの位置そのものではない。どこを通っているかが見えれば足りる）。
            const std::size_t np = j.points.size();
            const std::size_t segs = np > 1 ? np - 1 : 0;
            auto ropePoint = [&](std::size_t k, filament::math::float3& out) {
                const int o = k < j.via.size() ? j.via[k] : 0;
                if (o == 1 || o == 2) {
                    const int body = o == 1 ? j.bodyA : j.bodyB;
                    if (body >= 0) return endpoint(body, j.points[k], out);
                }
                out = {float(j.points[k].x), float(j.points[k].y), float(j.points[k].z)};
                return true;
            };
            const bool show = !broken && showJointLines;
            for (std::size_t s = 0; s < std::max<std::size_t>(segs, 2); ++s) {
                const std::size_t li = s < 2 ? i * 2 + s : extraNext++;
                filament::math::float3 p0{0.0f}, p1{0.0f};
                const bool segOk = s < segs && ropePoint(s, p0) && ropePoint(s + 1, p1);
                renderer_.setJointLine(li, p0, p1, col, show && segOk);
            }
            continue;
        }
        if (!ok || broken || !showJointLines) {
            renderer_.setJointLine(i * 2, pa, pb, col, false);
            renderer_.setJointLine(i * 2 + 1, pa, pb, col, false);
            continue;
        }
        if (editing) {
            renderer_.setJointLine(i * 2, pa, anchor, col, true);
            renderer_.setJointLine(i * 2 + 1, anchor, pb, col, true);
        } else {
            renderer_.setJointLine(i * 2, pa, pb, col, true);
            renderer_.setJointLine(i * 2 + 1, pa, pb, col, false);
        }
    }

    // ---- 環境光 -----------------------------------------------------------
    // HDR のデコードと GPU プリフィルタは重い（数十〜数百 ms）ので、
    // オブジェクト一覧のロックを持ったままやらない - 物理スレッドを
    // 止めないため。dirty と desc だけロック中に取り出して、外で適用する。
    ed::EnvironmentDesc envPending;
    bool applyEnv = false;
    if (envDirty_) {
        envDirty_ = false;
        envPending = environment_;
        applyEnv = true;
    }
    // 描画設定（<visual>）も同じ扱い。色作り（トーンマップの LUT）を焼く
    // ことがあるので、オブジェクト一覧のロックは持たずに適用する。
    ed::RenderDesc renderPending;
    bool applyRender = false;
    if (renderDirty_) {
        renderDirty_ = false;
        renderPending = render_;
        applyRender = true;
    }
    // テレインも同じ扱い。全チャンクのメッシュ化（解像度 1024 で 16x16
    // チャンク）とテクスチャの読込はロックの外で。格子は dirty と同じロックの
    // 中で取り出す（publishTerrainField が同じロックの中で差し替えるので組が揃う）。
    // 筆が触ったチャンクの矩形（terrainChunkDirty_）と塗ったセルの矩形
    // （terrainSplatDirty_）も同じロックで取り出して空に戻す。
    bool terrainMesh = false, terrainSurface = false, terrainOn = false;
    wizengine::terrain::GridRect terrainChunks, terrainSplat;
    ed::TerrainDesc terrainPending;
    wizengine::terrain::TerrainLayers terrainLayersPending;
    std::shared_ptr<const wizengine::terrain::HeightField> terrainFieldPending;
    if (terrainMeshDirty_ || terrainSurfaceDirty_ || terrainLayersDirty_ ||
        !terrainChunkDirty_.empty() || !terrainSplatDirty_.empty()) {
        terrainMesh = terrainMeshDirty_;
        // 表面（色・材質）と層（テクスチャ・法線・マスクの画像とタイル・粗さ・金属・
        // 法線の強さ）はどちらも setTerrainSurface 1 回で入れる。層の画像を読み直す
        // のは、パスが変わった画像だけ（Renderer が層ごとに前回のパスを覚えている）
        // = 色や数値だけの変更で画像は読まない。
        terrainSurface = terrainSurfaceDirty_ || terrainLayersDirty_;
        terrainChunks = terrainChunkDirty_;
        terrainSplat = terrainSplatDirty_;
        terrainMeshDirty_ = false;
        terrainSurfaceDirty_ = false;
        terrainLayersDirty_ = false;
        terrainChunkDirty_ = wizengine::terrain::GridRect{};
        terrainSplatDirty_ = wizengine::terrain::GridRect{};
        terrainOn = hasTerrain_;
        terrainPending = terrain_;
        terrainLayersPending = terrainLayers_;
        if (terrainMesh || !terrainChunks.empty() || !terrainSplat.empty()) {
            terrainFieldPending = terrainField();  // 末端のロック
        }
    }
    // 地面とテレインの置き場所（エンティティの変換だけ = 安いのでロックの中で）。
    // Renderer は値を覚えていて、後から作り直した地面・チャンクにも当てる。
    if (groundPoseDirty_) {
        groundPoseDirty_ = false;
        renderer_.setGroundTransform(
            toFilament(placementPose(ground_.position, ground_.rotation)));
    }
    if (terrainPoseDirty_) {
        terrainPoseDirty_ = false;
        BodyTransform pose;
        copyTerrainFieldAndPose(pose);  // 末端のロック
        renderer_.setTerrainTransform(toFilament(pose));
    }
    // 掘れる地面から離れた粒（v55）。頂点はロックの外で作る。
    bool looseDirty = false;
    std::vector<float> loosePending;
    if (deformParticlesDirty_) {
        deformParticlesDirty_ = false;
        looseDirty = true;
        loosePending = deformParticles_;
    }
    lk.unlock();
    if (looseDirty) drawLooseParticles(loosePending);
    if (terrainMesh || terrainSurface || !terrainChunks.empty() || !terrainSplat.empty()) {
        syncTerrain(terrainMesh, terrainChunks, terrainSplat, terrainSurface, terrainOn,
                    terrainPending, terrainLayersPending, terrainFieldPending);
    }
    if (applyRender) {
        renderer_.setRenderSettings(wizengine::toRendererSettings(renderPending));
    }
    if (applyEnv) {
        // 背景に出すかどうかは環境マップの読み込みとは別（HDR を読み直さず
        // 切り替えられる）。先に希望を伝えてから読み込む。
        renderer_.setSkyboxEnabled(envPending.skybox);
        if (envPending.hdr.empty()) {
            renderer_.clearEnvironment();
            LOGI("scene", "environment: none (flat ambient)");
        } else {
            try {
                renderer_.loadEnvironment(envPending.hdr,
                                          float(envPending.intensity));
            } catch (const wizengine::AssetError& e) {
                // 環境光はシーン文書の内容（手で書ける）なので、読めなくても
                // シーンは止めない。前の環境（または一様アンビエント）のまま。
                LOGW("scene", "environment '%s': %s", envPending.hdr.c_str(),
                     e.what());
            }
        }
        // 背景だけ別のパノラマ（<environment sky>）。背景を出さないなら読まない。
        // 明るさは画素の倍率で持つ（Renderer::loadSky の注記）: 環境光の強さとの比。
        const std::string sky = envPending.skybox ? envPending.sky : std::string();
        const double lightIntensity = envPending.hdr.empty() ? 30000.0 : envPending.intensity;
        const double skyIntensity =
            envPending.skyIntensity > 0.0 ? envPending.skyIntensity : lightIntensity;
        const float skyScale =
            lightIntensity > 1e-6 ? float(skyIntensity / lightIntensity) : 1.0f;
        try {
            renderer_.loadSky(sky, skyScale);
        } catch (const wizengine::AssetError& e) {
            LOGW("scene", "environment sky '%s': %s", sky.c_str(), e.what());
        }
    }
    // ロックを外した後の口（重い描画側の仕事。登録の順）。
    for (auto& c : components_) c->onRenderUnlocked(*this);
}
