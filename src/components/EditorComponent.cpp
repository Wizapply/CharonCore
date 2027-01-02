#include "components/EditorComponent.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "document/EditorTypes.h"
#include "core/KeyName.h"
#include "core/Log.h"
#include "physics/ModelImport.h"
#include "scene/Scene.h"
#include "scene/TableImport.h"
#include "document/SceneDocument.h"
#include "formula/FormulaText.h"
#include "scene/SceneMath.h"
#include "formula/Formula.h"

namespace ed = wizengine::editor;

namespace {

// 何も指定されずに「置く」と言われたときの場所: カメラの正面、地面の上。
// 視線が地面と交わらない（空を向いている）ときは 4m 先に置く。
ed::Vec3d placeInFrontOf(Scene& scene, std::size_t camIndex, double halfHeight) {
    const auto basis = scenemath::cameraBasis(scene.camera(camIndex));
    if (!basis.valid) return {0.0, halfHeight, 0.0};

    scenemath::Vec3 p = basis.eye + basis.forward * 4.0;
    const double t = scenemath::rayHitsGround(basis.eye, basis.forward, 0.0);
    if (t > 0.5 && t < 40.0) p = basis.eye + basis.forward * t;
    return {p.x(), std::max(0.0, p.y()) + halfHeight, p.z()};
}

// リクエストが指しているイベントアセットの名前（正規化済み。無ければ空）。
// ノード・ワイヤーの操作は必ずこれを伴う - 名前が空なら Scene 側で
// 「イベントが見つかりません」になって何も起きない。
std::string eventAssetName(const nlohmann::json& msg) {
    if (!msg.contains("asset") || !msg["asset"].is_string()) return std::string();
    return ed::sanitizeEventName(msg["asset"].get<std::string>());
}

// ノードの追加・更新（node.add / node.set）でブラウザから受けて積むノードの欄（NodeDesc の
// JSON のキー。中身の読み方と丸めは nodeFromJson / clampNode）。
constexpr const char* kNodeArgKeys[] = {"x",   "y",    "target",  "other", "seconds", "color",
                                        "vec", "value", "element", "prop", "text"};

// そのカメラが今つかんでいるオブジェクト番号（無ければ -1）。
int selectionOf(Scene& scene, std::size_t camIndex) {
    const std::size_t sel = scene.boxController(camIndex).selected();
    return sel == BoxController::kNone ? -1 : int(sel);
}

}  // namespace

bool EditorComponent::onCommand(Scene& scene, std::size_t camIndex,
                                const nlohmann::json& msg) {
    const std::string cmd = msg.value("cmd", "");
    EditorState& state = scene.editor();
    // シーンを書き換える操作（edit.*、sim を除く）はエディタカメラのページ
    // 専用。UI 側も Inspector タブを隠しているが、判定はサーバーが持つ
    // （リクエストは誰でも作れるため）。受け取って捨てる = true を返して
    // コマンドは消費する。
    // エディタ機能の無い起動（Window モード）では、どのページもエディタカメラでない
    // ものとして扱う = edit.* は弾き、edit.param.set は値だけになる。
    const bool editingEnabled = scene.editorEnabled();
    const bool isEditorCam = editingEnabled && camIndex == scene.editorCamera();

    // ---- モード切替 -------------------------------------------------------
    // モード切替だけは**どのカメラのページからでも**受ける。シーンの中身を
    // 書き換える操作ではないし、Camera 1/2 で観察しながら回す・止めるのは
    // 普通の使い方のため。エディタカメラはあくまで「編集できる」カメラで
    // あって、「モードを握る」カメラではない。
    if (cmd == "mode") {
        const ed::AppMode target =
            ed::modeFromName(msg.value("mode", ""), state.mode());
        // シミュレートに入るときは一時停止を解除する。前回止めた状態が
        // 残っていると「開始したのに動かない」に見えるため。
        if (target == ed::AppMode::Simulate) tuning_.paused.store(false);
        if (target == ed::AppMode::Editor && !editingEnabled) {
            state.setStatus("この起動（Window モード）ではエディタは使えません");
            return true;
        }
        state.requestMode(target);
        return true;
    }

    // ---- メッセージの送信（イベントのトリガー OnMessage が名前で受ける）--------
    // event.send {name}。シミュレート中だけ・どのカメラのページからでも（Pause と同じ =
    // シーンの書き換えではない）。シミュレートの AI の message もこれと同じ口
    // （Scene::postMessage）を通る。
    if (cmd == "event.send") {
        const std::string raw = (msg.contains("name") && msg["name"].is_string())
                                    ? msg["name"].get<std::string>()
                                    : std::string();
        const std::string name = wizengine::sanitizeSafeName(raw);
        if (name.empty() || name != raw) {
            state.setStatus("メッセージの名前は英数字と _ - で付けてください");
        } else if (!scene.postMessage(name)) {
            state.setStatus("メッセージはシミュレート中だけ送れます");
        }
        return true;
    }

    // ---- キーを押した（イベントの OnKey）---------------------
    // key {key} は従来どおり単発。down 付きは押下・解放、refresh は押下の有効期限だけを延ばす。
    // エディタでは黙って捨てる（ブラウザはモードを見ずに送ってくることがある）。
    if (cmd == "key") {
        const std::string raw = (msg.contains("key") && msg["key"].is_string())
                                    ? msg["key"].get<std::string>()
                                    : std::string();
        Scene::KeyAction action = Scene::KeyAction::Tap;
        if (msg.contains("down")) {
            if (!msg["down"].is_boolean()) return true;
            action = msg["down"].get<bool>() ? Scene::KeyAction::Down : Scene::KeyAction::Up;
        }
        if (msg.contains("refresh")) {
            if (!msg["refresh"].is_boolean() || action != Scene::KeyAction::Down) return true;
            if (msg["refresh"].get<bool>()) action = Scene::KeyAction::Refresh;
        }
        scene.postKey(wizengine::normalizeKeyName(raw), camIndex, action);
        return true;
    }

    // ---- ゲームパッドのいまの状態（イベントの OnPad）---------------
    // pad {pad: 1〜4, buttons: [名前], lx, ly, rx, ry, lt, rt}。connected: false = 外した。
    if (cmd == "pad") {
        namespace pad = wizengine::pad;
        pad::State s;
        s.connected = !(msg.contains("connected") && msg["connected"] == false);
        if (msg.contains("buttons") && msg["buttons"].is_array()) {
            for (const auto& b : msg["buttons"]) {
                const int i = b.is_string() ? pad::indexOf(pad::buttonNames(), b.get<std::string>()) : -1;
                if (i >= 0) s.buttons |= 1u << i;
            }
        }
        for (std::size_t i = 0; i < pad::kAxes; ++i) {
            s.axis[i] = ed::jsonNumber(msg, pad::axisNames()[i], 0.0);
        }
        scene.postPad(ed::jsonInt(msg, "pad", 1) - 1, camIndex, s);
        return true;
    }

    // ---- ライト / カメラの選択（サイドバーのクリック）----------------------
    // シーンは書き換えないが、エディタ選択はエディタモード×エディタカメラ
    // 専用の状態なので同じ縛りにする。選択の実体は EditorState の atomic。
    // プレハブ編集モードの部品の選択（Inspector の一覧のクリック）。
    if (cmd == "select.part") {
        if (!isEditorCam || !state.isEditor()) return true;
        const int index = msg.value("index", -1);
        if (index < 0 || state.prefabEditObject() < 0) {
            if (state.selKind() == EditorState::SelKind::Part) state.clearSel();
            return true;
        }
        scene.boxController(camIndex).setSelected(BoxController::kNone);
        state.setSel(EditorState::SelKind::Part, index);
        return true;
    }

    // 構造編集モードのノードの選択（Inspector の一覧・ビームの相手のクリック）。
    if (cmd == "select.node") {
        if (!isEditorCam || !state.isEditor()) return true;
        const int index = ed::jsonInt(msg, "index", -1);
        if (index < 0 || state.nodeBeamEditObject() < 0) {
            if (state.selKind() == EditorState::SelKind::Node) state.clearSel();
            return true;
        }
        scene.boxController(camIndex).setSelected(BoxController::kNone);
        state.setSel(EditorState::SelKind::Node, index);
        return true;
    }

    // 地面 / テレイン（シーンに 1 つずつのオブジェクト。階層一覧のクリック）。
    // index < 0 で解除。無いもの（削除した地面・外したテレイン）は選ばせない。
    if (cmd == "select.ground" || cmd == "select.terrain") {
        if (!isEditorCam || !state.isEditor()) return true;
        const bool ground = cmd == "select.ground";
        const EditorState::SelKind kind =
            ground ? EditorState::SelKind::Ground : EditorState::SelKind::Terrain;
        if (ed::jsonInt(msg, "index", 0) < 0) {
            if (state.selKind() == kind) state.clearSel();
            return true;
        }
        auto lk = scene.lockObjects();  // ground_ / hasTerrain_ は構造ロック下
        if (ground ? scene.groundEnabled() : scene.hasTerrain()) {
            scene.boxController(camIndex).setSelected(BoxController::kNone);
            state.setSel(kind, 0);
        }
        return true;
    }

    // 水面 / 流体粒子（シーンに 1 つずつのオブジェクト。階層一覧のクリック）。
    // index < 0 で解除。流体粒子は block = 選ぶ水の箱の番号（-1 / 省略 = 流体全体）。
    // 無いもの・範囲外の箱は選ばせない（設計値は EditorState が持つ = 構造ロックは要らない）。
    if (cmd == "select.water" || cmd == "select.fluid") {
        if (!isEditorCam || !state.isEditor()) return true;
        const bool water = cmd == "select.water";
        const EditorState::SelKind kind =
            water ? EditorState::SelKind::Water : EditorState::SelKind::Fluid;
        if (ed::jsonInt(msg, "index", 0) < 0) {
            if (state.selKind() == kind) state.clearSel();
            return true;
        }
        int block = -1;
        if (water) {
            if (!state.hasWater()) return true;
        } else {
            if (!state.hasFluid()) return true;
            block = ed::jsonInt(msg, "block", -1);
            if (block < -1 || (block >= 0 && std::size_t(block) >= state.fluid().blocks.size())) {
                return true;
            }
        }
        scene.boxController(camIndex).setSelected(BoxController::kNone);
        state.setSel(kind, 0, block);
        return true;
    }

    if (cmd == "select.light" || cmd == "select.camera") {
        if (!isEditorCam || !state.isEditor()) return true;
        const int index = msg.value("index", -1);
        if (index < 0) {
            state.clearSel();
            return true;
        }
        auto lk = scene.lockObjects();
        if (cmd == "select.light") {
            if (std::size_t(index) < scene.lightCount() &&
                scene.lightAlive(std::size_t(index))) {
                scene.boxController(camIndex).setSelected(BoxController::kNone);
                state.setSel(EditorState::SelKind::Light, index);
            }
        } else {
            // エディタカメラ自身は選ばせない（自分の目は動かせない）。
            if (std::size_t(index) < scene.cameraCount() &&
                scene.cameraActive(std::size_t(index)) &&
                std::size_t(index) != scene.editorCamera()) {
                scene.boxController(camIndex).setSelected(BoxController::kNone);
                state.setSel(EditorState::SelKind::Camera, index);
            }
        }
        return true;
    }

    if (cmd.rfind("edit.", 0) != 0) return false;  // not ours
    const std::string what = cmd.substr(5);
    // シミュレート設定（edit.sim）だけは全カメラから変えられる。Physics タブ
    // は全ページにあり、隣に並ぶ Solver や Rate は誰でも触れるのに、これだけ
    // 効かないのは分かりにくいため。シーンの中身を書き換える操作ではない。
    // パラメータの値（edit.param.set）も同じ: 走らせながらアクセル開度や
    // 目標値を変えるのは観察用のカメラからでも普通の使い方（追加・削除は
    // シーンの書き換えなのでエディタカメラだけ）。
    // 表のファイル（edit.table.set）も値の側: 別の地震波形で試すのは走らせながらの操作で、
    // エディタの無い Window / OpenXR モードの制御盤からも替える。
    if (what != "sim" && what != "param.set" && what != "table.set" && !isEditorCam) return true;
    // シミュレート設定もシーンの中身（保存される物理の設定）なので、エディタ機能の
    // 無い起動では受けない。
    if (what == "sim" && !editingEnabled) return true;
    // ライトとカメラの編集は**エディタモード専用**。オブジェクトの edit.set
    // などはシミュレート中の物性いじりに使えるが、照明と視点の設計は
    // エディタの仕事、という整理（ユーザー指定）。
    if ((what.rfind("light.", 0) == 0 || what.rfind("camera.", 0) == 0) &&
        !state.isEditor()) {
        return true;
    }

    // ---- 追加 -------------------------------------------------------------
    // プレハブだけの物（アセットパネルの 🧩 タイル: 階段 stairs など）: geom の無い固定の
    // ボディにプレハブを付けて、カメラの正面の地面に置く。ローカル +Z はカメラの前向きを
    // 水平に落とした向きへ。高さは物理スレッドが部品の範囲から決める（groundPrefab =
    // 一番低い部品が地面に着く。ライブラリから読み込んだ直後でも、物理スレッドでは
    // 読み込みの Op が先に済んでいる）。
    if (what == "add" && msg.contains("prefab") && msg["prefab"].is_string() &&
        msg.value("shape", "none") == "none") {
        const std::string prefab = ed::sanitizeEventName(msg["prefab"].get<std::string>());
        if (prefab.empty()) return true;
        const ed::Vec3d base = placeInFrontOf(scene, camIndex, 0.0);
        const auto basis = scenemath::cameraBasis(scene.camera(camIndex));
        double fx = 0.0, fz = -1.0;
        if (basis.valid) {
            const double len = std::sqrt(basis.forward.x() * basis.forward.x() +
                                         basis.forward.z() * basis.forward.z());
            if (len > 1e-6) {
                fx = basis.forward.x() / len;
                fz = basis.forward.z() / len;
            }
        }
        // ローカル +Z を前向きへ（R = Ry(yaw)、(0,0,1) → (sin, 0, cos)）。
        const double yawDeg = std::atan2(fx, fz) * 180.0 / scenemath::kPi;
        ed::BodyDesc d;
        d.name = prefab;
        d.shape = ed::ShapeKind::None;   // 見た目も当たりも部品だけ
        d.collision = ed::ShapeKind::None;
        d.position = base;
        d.rotation = {0.0, yawDeg, 0.0};
        d.mass = 50.0;
        d.fixed = true;
        d.prefab = prefab;
        EditorState::Op op;
        op.kind = "add";
        op.args = ed::toJson(ed::clampBody(d));
        op.args["groundPrefab"] = true;
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "add") {
        ed::BodyDesc d;
        d.shape = ed::shapeFromName(msg.value("shape", "box"), ed::ShapeKind::Box);
        d.collision = d.shape;
        // メッシュ（glTF）を置く場合はアセット名が要る。実在の検証は
        // createObject が行う（見つからなければ球で描く）。
        if (d.shape == ed::ShapeKind::Model && msg.contains("mesh") &&
            msg["mesh"].is_string()) {
            d.mesh = msg["mesh"];
        }
        const double size = msg.value("size", 0.5);
        d.size = {size, size, size};
        d.mass = msg.value("mass", 1.0);
        d.fixed = msg.value("fixed", false);
        d.color = ed::colorFromHex(msg.value("color", ""), d.color);
        // 当たり判定の形と置く向き（ガウシアンスプラッティングのタイルが使う: 見た目だけ
        // = collision "none"、COLMAP の Y 下を起こす回転）。メッシュ以外に書いた none は
        // clampBody が見た目の形へ戻す。
        d.collision = ed::shapeFromName(ed::jsonString(msg, "collision", ""), d.collision);
        if (msg.contains("rotation") && msg["rotation"].is_object()) {
            const auto& r = msg["rotation"];
            d.rotation = {ed::jsonNumber(r, "x", 0.0), ed::jsonNumber(r, "y", 0.0),
                          ed::jsonNumber(r, "z", 0.0)};
        }
        // ソフトボディ（アセットパネルの 🫧 タイル）。`soft: true` か
        // `soft: {enabled, res, ...}`。中身は bodyFromJson と同じ読み方。
        if (msg.contains("soft")) {
            nlohmann::json only;
            only["soft"] = msg["soft"];
            d = ed::bodyFromJson(only, d);
            // メッシュのソフトボディは無い（格子は箱か球）。
            if (d.hasSoft && d.shape == ed::ShapeKind::Model) {
                d.shape = ed::ShapeKind::Box;
                d.collision = ed::ShapeKind::Box;
                d.mesh.clear();
            }
        }
        // ノード＆ビーム構造（アセットパネルの 🕸 タイルのダブルクリック）。`nodebeam: 名前`。
        // 代理は geom の無い固定のフレームで、原点は資産のローカルの原点（車の雛形は床の
        // 中心の真下の地面）= カメラ正面の地面に置けばそのまま立つ。
        bool nodeBeam = false;
        if (msg.contains("nodebeam") && msg["nodebeam"].is_string()) {
            nlohmann::json only;
            only["nodebeam"] = msg["nodebeam"];
            d = ed::bodyFromJson(only, d);
            nodeBeam = !d.nodebeam.empty();
            if (nodeBeam) {
                d.color = ed::colorFromHex(msg.value("color", ""), ed::Color3{0.55f, 0.04f, 0.03f});
                if (d.name.empty()) d.name = d.nodebeam;
            }
        }
        d = ed::clampBody(d);

        if (msg.contains("x") && msg.contains("y") && msg.contains("z")) {
            d.position = {msg.value("x", 0.0), msg.value("y", 1.0),
                          msg.value("z", 0.0)};
        } else {
            d.position = placeInFrontOf(scene, camIndex, nodeBeam ? 0.0 : d.size.y * 0.5);
        }

        EditorState::Op op;
        op.kind = "add";
        op.args = ed::toJson(d);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 削除・複製・下に置く ---------------------------------------------
    if (what == "remove" || what == "duplicate" || what == "drop") {
        // 下に置くのはエディタだけ（シミュレート中は重力の仕事）。
        if (what == "drop" && !state.isEditor()) return true;
        const int index = msg.value("index", selectionOf(scene, camIndex));
        if (index < 0) return true;  // 何も選んでいない: 黙って無視
        EditorState::Op op;
        op.kind = what;
        op.args = {{"index", index}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- プロパティ変更 ---------------------------------------------------
    if (what == "solid" && editingEnabled) {
        EditorState::Op op;
        op.kind = "solid";
        op.camera = camIndex;
        op.args = msg;
        state.push(std::move(op));
        return true;
    }
    if (what == "set") {
        const int index = msg.value("index", selectionOf(scene, camIndex));
        if (index < 0) return true;
        // 送られてきたキーだけを積む（bodyFromJson が「無いキーは今の値」と
        // いう作りなので、部分更新がそのまま通る）。
        nlohmann::json args;
        args["index"] = index;
        for (const char* key : {"name", "shape", "collision", "mass", "fixed", "kinematic", "grabbable",
                                "color", "size", "position", "rotation",
                                "soft", "surface", "strength", "layer", "nocollide",
                                "gravity", "velocity", "angularVelocity",
                                "force", "torque"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- ジョイント -------------------------------------------------------
    if (what == "joint.add") {
        ed::JointDesc j;
        j.kind = ed::jointFromName(msg.value("kind", "revolute"), j.kind);
        // A を省いたらこのカメラの選択、B を省いたら地面。「選んだ物を壁に
        // ちょうつがいで留める」が一番よくある操作なので、それを既定にする。
        j.bodyA = msg.value("a", selectionOf(scene, camIndex));
        j.bodyB = msg.value("b", -1);
        j.name = msg.value("name", std::string());
        j.distance = msg.value("distance", 0.0);
        if (j.bodyA < 0 && j.bodyB < 0) return true;  // 地面同士は無意味

        nlohmann::json args = ed::toJson(j);
        // リミット・モータ・ばね・破断・歯車比など（送られたものだけ。
        // jointFromJson が「無いキーは今の値」なので部分指定がそのまま通る）。
        for (const char* key : {"limited", "limitLo", "limitHi", "motor", "motorTarget", "motorTarget2",
                                "stiffness", "damping", "breakForce", "breakLateral", "enabled", "ratio", "epicyclic", "pitch",
                                "anchor2", "axis2", "rotStiffness", "rotDamping", "linCompliance",
                                "rotCompliance", "linComplianceAxial", "rotComplianceAxial",
                                "complianceDamping", "motorMaxForce", "motorCompliance",
                                "linSlack", "rotSlack", "coneAngle1", "coneAngle2",
                                "friction", "coneFriction"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        // アンカーと軸: 指定があればそれ、無ければ物理スレッド側で
        // 2 体の中点を使う（"anchor" を落として渡すのが合図）。
        if (msg.contains("anchor")) {
            args["anchor"] = msg["anchor"];
        } else if (msg.contains("x") && msg.contains("y") && msg.contains("z")) {
            args["anchor"] = {{"x", msg.value("x", 0.0)},
                              {"y", msg.value("y", 0.0)},
                              {"z", msg.value("z", 0.0)}};
        } else {
            args.erase("anchor");
        }
        if (msg.contains("axis")) {
            args["axis"] = msg["axis"];
        } else if (msg.contains("ax") || msg.contains("ay") ||
                   msg.contains("az")) {
            args["axis"] = {{"x", msg.value("ax", 0.0)},
                            {"y", msg.value("ay", 1.0)},
                            {"z", msg.value("az", 0.0)}};
        }

        EditorState::Op op;
        op.kind = "joint.add";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "joint.remove") {
        EditorState::Op op;
        op.kind = "joint.remove";
        op.args = {{"index", msg.value("index", -1)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // 既にあるジョイントの値の変更（種類・軸・リミット・モータ・ばね・破断
    // など。送られたキーだけ）。シミュレート中なら作り直して即反映する。
    if (what == "joint.set") {
        const int index = ed::jsonInt(msg, "index", -1);
        if (index < 0) return true;
        nlohmann::json args;
        args["index"] = index;
        for (const char* key : {"name", "kind", "a", "b", "anchor", "axis", "distance",
                                "limited", "limitLo", "limitHi", "motor", "motorTarget", "motorTarget2",
                                "stiffness", "damping", "breakForce", "breakLateral", "enabled", "ratio", "epicyclic", "pitch",
                                "anchor2", "axis2", "rotStiffness", "rotDamping", "linCompliance",
                                "rotCompliance", "linComplianceAxial", "rotComplianceAxial",
                                "complianceDamping", "motorMaxForce", "motorCompliance",
                                "linSlack", "rotSlack", "coneAngle1", "coneAngle2",
                                "friction", "coneFriction"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "joint.set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- ケーブル（FEA）----------------------------------------------------
    // ジョイントと同じ配管。a を省いたらこのカメラの選択、b を省いたら地面
    // （固定点）。端の位置（anchorA / anchorB）を省いたら物理スレッド側で
    // 留め先の中心（地面なら真上）にする。
    if (what == "cable.add") {
        nlohmann::json args;
        args["a"] = ed::jsonInt(msg, "a", selectionOf(scene, camIndex));
        args["b"] = ed::jsonInt(msg, "b", -1);
        if (ed::jsonInt(args, "a", -1) < -2 || ed::jsonInt(args, "b", -1) < -2) return true;
        for (const char* key : {"name", "anchorA", "anchorB", "segments", "diameter",
                                "density", "young", "damping", "collide", "color"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "cable.add";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "cable.remove") {
        EditorState::Op op;
        op.kind = "cable.remove";
        op.args = {{"index", ed::jsonInt(msg, "index", -1)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "cable.set") {
        const int index = ed::jsonInt(msg, "index", -1);
        if (index < 0) return true;
        nlohmann::json args;
        args["index"] = index;
        for (const char* key : {"name", "a", "b", "anchorA", "anchorB", "segments",
                                "diameter", "density", "young", "damping", "collide",
                                "color"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "cable.set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 取込（URDF / OpenSim / ADAMS。Chrono::Parsers）------------------
    // ファイル名は assets/ 相対のみ（他の assets 参照と同じ関所）。パース
    // そのものは物理スレッド（一時的な Chrono の系を作るため）。
    if (what == "import") {
        const std::string file = msg.value("file", std::string());
        if (!ed::assetFileAllowed(file)) {
            state.setStatus("取込: ファイル名が不正です（assets/ 相対のみ）");
            return true;
        }
        if (!wizengine::importAvailable()) {
            state.setStatus("取込: このビルドには Chrono::Parsers がありません "
                            "(-DWIZ_WITH_CHRONO_PARSERS=ON)");
            return true;
        }
        EditorState::Op op;
        op.kind = "import";
        op.args = {{"file", file}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- イベントアセット（ノードエディタ）--------------------------------
    // edit.set と同じくモードは問わない: シミュレートを回しながらトリガーや
    // アクションを調整して発火を確かめる、という使い方を許す。
    // ノード / ワイヤーの操作は必ず「どのアセットか」を伴う（同じ id が別の
    // アセットにも居るので、名前が無いと別のノードを触ってしまう）。
    if (what == "event.add" || what == "event.remove") {
        const std::string raw =
            (msg.contains("name") && msg["name"].is_string())
                ? msg["name"].get<std::string>()
                : std::string();
        const std::string name = ed::sanitizeEventName(raw);
        if (name.empty()) {
            state.setStatus("イベント名は英数字と _ - だけです");
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}};
        // event.add の shared = 共通化して作る（イベントライブラリへ）。
        if (msg.contains("shared") && msg["shared"].is_boolean()) {
            op.args["shared"] = msg["shared"].get<bool>();
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // グローバル（ライブラリ）のアセット: kind = event / formula / prefab。
    // share = グローバルにする、unshare = このシーン専用（ローカル）に戻す、
    // import = グローバルのものをこのシーンで使う、delete = ライブラリのファイルを
    // ごみ箱へ、refresh = 一覧の取り直し。実体は Scene::applyLibraryOp。
    if (what == "lib.share" || what == "lib.unshare" || what == "lib.import" ||
        what == "lib.delete" || what == "lib.refresh") {
        EditorState::Op op;
        op.kind = what;
        if (what != "lib.refresh") {
            const std::string kind = ed::jsonString(msg, "kind", "");
            if (kind != "event" && kind != "formula" && kind != "prefab") return true;
            const std::string name = ed::sanitizeEventName(ed::jsonString(msg, "name", ""));
            if (name.empty()) return true;
            op.args["kind"] = kind;
            op.args["name"] = name;
        }
        if (msg.contains("overwrite") && msg["overwrite"].is_boolean()) {
            op.args["overwrite"] = msg["overwrite"].get<bool>();
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    // assets/ のメッシュファイルをこのシーンに宣言する（グローバルのメッシュを置く前）。
    if (what == "mesh.add") {
        const std::string file = ed::jsonString(msg, "file", "");
        if (!ed::assetFileAllowed(file)) return true;
        EditorState::Op op;
        op.kind = "mesh.add";
        op.args["file"] = file;
        op.args["name"] = ed::sanitizeEventName(ed::jsonString(msg, "name", ""));
        op.args["scale"] = ed::jsonNumber(msg, "scale", 1.0);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // イベントライブラリ（共通化したイベント。assets/events/<名前>.xml）:
    // share = 今のシーンのイベントを共通化、unshare = このシーン専用に戻す、
    // import = ライブラリから読み込む、libdelete = ライブラリのファイルを
    // ごみ箱へ、refresh = 一覧の取り直し（ブラウザのタブに戻ったとき）。
    if (what == "event.share" || what == "event.unshare" || what == "event.import" ||
        what == "event.libdelete" || what == "event.refresh") {
        EditorState::Op op;
        op.kind = what;
        if (what != "event.refresh") {
            const std::string name = ed::sanitizeEventName(ed::jsonString(msg, "name", ""));
            if (name.empty()) return true;
            op.args["name"] = name;
        }
        if (msg.contains("overwrite") && msg["overwrite"].is_boolean()) {
            op.args["overwrite"] = msg["overwrite"].get<bool>();
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "event.attach" || what == "event.detach") {
        const std::string name = ed::sanitizeEventName(
            (msg.contains("name") && msg["name"].is_string())
                ? msg["name"].get<std::string>()
                : std::string());
        if (name.empty()) return true;
        // 付け先: -1（既定）= ワールド、0 以上 = オブジェクト番号。省略時は
        // 「いま選んでいるオブジェクト」（Inspector の付けるボタン）。
        int target = ed::jsonInt(msg, "target", -2);
        if (target == -2) target = selectionOf(scene, camIndex);
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}, {"target", target}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "node.add") {
        // kind も型を確かめてから読む（/input は生 JSON。文字列以外が来ても
        // 落とさず既定にする - jsonInt / jsonNumber と同じ理由）。
        const std::string kindName =
            (msg.contains("kind") && msg["kind"].is_string())
                ? msg["kind"].get<std::string>()
                : std::string();
        const ed::NodeKind kind =
            ed::nodeKindFromName(kindName, ed::NodeKind::OnCollision);
        nlohmann::json args;
        for (const char* key : kNodeArgKeys) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        args["kind"] = ed::nodeKindName(kind);  // 名前の揺れはここで正規化
        args["asset"] = eventAssetName(msg);
        // 衝突トリガーの「向き」は零（問わない）から始める - NodeDesc の vec の
        // 既定は ApplyImpulse 向けの (0, 5, 0) なので。
        if (kind == ed::NodeKind::OnCollision && !msg.contains("vec")) {
            args["vec"] = {{"x", 0.0}, {"y", 0.0}, {"z", 0.0}};
        }
        // カメラのアクションは数字の欄を別の意味で使うので、その種類の既定値
        // から始める（XML の読み込みと同じ EditorTypes.h の定数）。
        if (kind == ed::NodeKind::CameraBehind) {
            if (!msg.contains("seconds")) args["seconds"] = ed::kBehindSmooth;
            if (!msg.contains("value")) args["value"] = 0.0;
        }
        // シーンの切り替えのフェードは「使わない・既定の秒数・黒」から（XML の読み込みと同じ）。
        // seconds と color の NodeDesc の既定はタイマー・色のノード向け。
        if (kind == ed::NodeKind::LoadScene) {
            if (!msg.contains("seconds")) args["seconds"] = ed::kSceneFadeSeconds;
            if (!msg.contains("value")) args["value"] = 0.0;
        }
        // アニメーションのつなぎ（seconds の NodeDesc の既定 1 秒はタイマー向け）。
        if (kind == ed::NodeKind::PlayAnim && !msg.contains("seconds")) {
            args["seconds"] = ed::kAnimFadeSeconds;
        }
        if (kind == ed::NodeKind::OnTouch && !msg.contains("value")) {
            args["value"] = ed::kTouchStrokeMeters;
        }
        if (kind == ed::NodeKind::OnNear && !msg.contains("value")) args["value"] = ed::kNearMeters;
        if (kind == ed::NodeKind::SetVar && !msg.contains("value")) args["value"] = 1.0;
        if (kind == ed::NodeKind::AppControl && !msg.contains("prop")) args["prop"] = "pause";
        if (ed::nodeIsCameraInput(kind) && !msg.contains("vec")) {
            args["vec"] = {{"x", kind == ed::NodeKind::CameraRotate ? ed::kCameraStepDegrees
                                 : kind == ed::NodeKind::CameraPan  ? ed::kCameraStepPx
                                                                    : ed::kCameraStepNotches},
                           {"y", 0.0},
                           {"z", 0.0}};
        }
        if (kind == ed::NodeKind::CameraOrbit && !msg.contains("vec")) {
            args["vec"] = {{"x", ed::kOrbitDistance},
                           {"y", ed::kOrbitElevation},
                           {"z", 0.0}};
        }
        if (kind == ed::NodeKind::CameraLookAt && !msg.contains("value")) {
            args["value"] = 0.0;
        }
        // オブジェクトを対象にするノードは、対象を省いたら -1 のまま
        // （= 付いている相手 / トリガーが渡した物）。アセットは付け回す
        // 部品なので、作った瞬間に特定の番号へ縛らない。ライトとカメラは
        // 「付いている相手」を持てないので、選んでいるものを既定にする。
        if (!msg.contains("target")) {
            switch (ed::nodeTargetKind(kind)) {
                case ed::NodeTargetKind::Light:
                    if (state.selKind() == EditorState::SelKind::Light) {
                        args["target"] = state.selIndex();
                    }
                    break;
                case ed::NodeTargetKind::Camera:
                    if (state.selKind() == EditorState::SelKind::Camera) {
                        args["target"] = state.selIndex();
                    } else {
                        // 選んでいなければ、エディタカメラ以外で最初に居る
                        // カメラ（Camera 1 など）- 編集の視点をイベントに
                        // 取られないように。他に無ければエディタカメラ
                        // （-1 のままだと動かないノードになる）。
                        const std::size_t editorCam = scene.editorCamera();
                        int cam = int(editorCam);
                        auto lk = scene.lockObjects();  // camerasActive_ は構造ロック下
                        for (std::size_t i = 0; i < scene.cameraCount(); ++i) {
                            if (i != editorCam && scene.cameraActive(i)) {
                                cam = int(i);
                                break;
                            }
                        }
                        args["target"] = cam;
                    }
                    break;
                case ed::NodeTargetKind::Object:
                case ed::NodeTargetKind::Joint:  // -1 = どのジョイントでも
                case ed::NodeTargetKind::Canvas:  // -1 = 押された Canvas / どれでも
                case ed::NodeTargetKind::None:
                    break;
            }
        }
        EditorState::Op op;
        op.kind = "node.add";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "node.set") {
        const int id = ed::jsonInt(msg, "id", -1);
        if (id < 0) return true;
        // 送られてきたキーだけを積む（updateGraphNode が「無いキーは今の値」）。
        nlohmann::json args;
        args["id"] = id;
        args["asset"] = eventAssetName(msg);
        for (const char* key : kNodeArgKeys) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "node.set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "node.remove") {
        EditorState::Op op;
        op.kind = "node.remove";
        op.args = {{"id", ed::jsonInt(msg, "id", -1)},
                   {"asset", eventAssetName(msg)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "wire.add" || what == "wire.remove") {
        EditorState::Op op;
        op.kind = what;
        op.args = {{"from", ed::jsonInt(msg, "from", -1)},
                   {"to", ed::jsonInt(msg, "to", -1)},
                   {"asset", eventAssetName(msg)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 計算式アセット（ノード式）------------------------------------------
    // イベントと同じ流儀。名前の規則も同じ（英数字と _ -）。ノードの種類は
    // 語彙表（formula/Formula.h）に無ければ積まない。
    if (what == "formula.add" || what == "formula.remove") {
        const std::string name = ed::sanitizeEventName(
            (msg.contains("name") && msg["name"].is_string())
                ? msg["name"].get<std::string>()
                : std::string());
        if (name.empty()) {
            state.setStatus("計算式の名前は英数字と _ - だけです");
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}};
        // template: 雛形の id（control/ControlTemplates.h。省略 = 空の式）。
        // target: 雛形が指すジョイント / オブジェクトの名前。
        if (msg.contains("template") && msg["template"].is_string()) {
            op.args["template"] = msg["template"].get<std::string>();
        }
        if (msg.contains("target") && msg["target"].is_string()) {
            op.args["target"] = ed::sanitizePortName(msg["target"].get<std::string>());
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // 数式のテキストで計算式を作る / 置き換える。壊れた式はキューに積まず、
    // 理由（行番号付き）をステータスへ（📄 XML の適用と同じ流儀）。
    if (what == "formula.text") {
        const std::string name = ed::sanitizeEventName(
            (msg.contains("name") && msg["name"].is_string()) ? msg["name"].get<std::string>()
                                                              : std::string());
        const std::string text = (msg.contains("text") && msg["text"].is_string())
                                     ? msg["text"].get<std::string>()
                                     : std::string();
        if (name.empty()) {
            state.setStatus("計算式の名前は英数字と _ - だけです");
            return true;
        }
        if (text.size() > 256 * 1024) {
            state.setStatus("式が大きすぎます（256 KB まで）");
            return true;
        }
        wizengine::formula::FormulaGraphDesc check;
        std::string err;
        if (!wizengine::formula::formulaFromText(text, name, check, err)) {
            state.setStatus("式のエラー: " + err);
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}, {"text", text}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "fnode.add" || what == "fnode.set" || what == "fnode.remove") {
        nlohmann::json args;
        args["asset"] = eventAssetName(msg);
        args["id"] = ed::jsonInt(msg, "id", -1);
        if (what == "fnode.add") {
            const std::string type =
                (msg.contains("type") && msg["type"].is_string())
                    ? msg["type"].get<std::string>()
                    : std::string();
            if (!wizengine::formula::formulaKind(type)) {
                state.setStatus("知らないノードの種類です: " + type);
                return true;
            }
            args["type"] = type;
        }
        for (const char* key : {"x", "y", "name", "params", "value", "label", "note"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = what;
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "fwire.add" || what == "fwire.remove") {
        EditorState::Op op;
        op.kind = what;
        op.args = {{"asset", eventAssetName(msg)},
                   {"from", ed::jsonInt(msg, "from", -1)},
                   {"fromPort", ed::jsonInt(msg, "fromPort", 0)},
                   {"to", ed::jsonInt(msg, "to", -1)},
                   {"port", ed::jsonInt(msg, "port", 0)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 制御器のパラメータ（式からは param:<name>）-------------------------
    // add {name, value, min, max}、remove {name}、set {name, value|min|max}。
    if (what == "param.add" || what == "param.remove" || what == "param.set") {
        const std::string raw = (msg.contains("name") && msg["name"].is_string())
                                    ? msg["name"].get<std::string>()
                                    : std::string();
        const std::string name = ed::sanitizeEventName(raw);
        if (name.empty() || name != raw) {
            state.setStatus("パラメータの名前は英数字と _ - で付けてください");
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}};
        for (const char* key : {"value", "min", "max", "step"}) {
            if (msg.contains(key) && msg[key].is_number()) op.args[key] = msg[key];
        }
        if (msg.contains("label") && msg["label"].is_string()) {
            op.args["label"] = ed::sanitizeLabel(msg["label"].get<std::string>(), 80);
        }
        if (msg.contains("options") && msg["options"].is_string()) {
            op.args["options"] = ed::sanitizeLabel(msg["options"].get<std::string>(), 400);
        }
        if (msg.contains("move") && msg["move"].is_number_integer()) op.args["move"] = msg["move"];
        // エディタカメラ以外のページから来た set は値だけ（範囲・表示名・並びは
        // 制御盤の設計 = シーンの書き換えなので、他の edit.* と同じくエディタ
        // カメラのページだけ）。
        if (!isEditorCam) {
            const nlohmann::json value = op.args.value("value", nlohmann::json());
            op.args = {{"name", name}};
            if (value.is_number()) op.args["value"] = value;
            else return true;
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 時系列の表（CSV）のファイルを替える -----------------------------------
    // set {name, file}: file は assets/ 相対。中身を確かめてから替える（scene/TableImport）。
    if (what == "table.set") {
        const auto r = wizengine::tableimport::useAssetFile(state, ed::jsonString(msg, "name", ""),
                                                            ed::jsonString(msg, "file", ""));
        state.setStatus(r.message);
        return true;
    }

    // ---- 制御盤のグラフ -------------------------------------------------------
    // add {title, signals, span}、remove {index}、set {index, title|signals|span|move}。
    // 中身の検査は chartFromJson（clampChart）が持つので、ここは鍵を選んで運ぶだけ。
    if (what == "chart.add" || what == "chart.remove" || what == "chart.set") {
        EditorState::Op op;
        op.kind = what;
        op.args = nlohmann::json::object();
        op.args["index"] = ed::jsonInt(msg, "index", -1);
        if (msg.contains("title") && msg["title"].is_string()) op.args["title"] = msg["title"];
        if (msg.contains("signals") && msg["signals"].is_array()) op.args["signals"] = msg["signals"];
        if (msg.contains("span") && msg["span"].is_number()) op.args["span"] = msg["span"];
        if (msg.contains("move") && msg["move"].is_number_integer()) op.args["move"] = msg["move"];
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 制御器（計算式をブロック線図として回す）----------------------------
    // add {formula, period}、remove {formula}、set {formula, period, enabled}。
    if (what == "control.add" || what == "control.remove" || what == "control.set") {
        const std::string formula = ed::sanitizeEventName(
            (msg.contains("formula") && msg["formula"].is_string())
                ? msg["formula"].get<std::string>()
                : std::string());
        if (formula.empty()) {
            state.setStatus("制御器にする計算式を選んでください");
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"formula", formula}};
        for (const char* key : {"period", "enabled"}) {
            if (msg.contains(key)) op.args[key] = msg[key];
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- ノード＆ビーム構造（右クリック「🕸 構造を編集」・Inspector の構造の節・
    //      アセットパネルの 🕸 タイル）。中身の型は物理スレッド（Scene::applyNodeBeamOp）が
    //      json の取り出し口で確かめる。index を省いた open / attach / detach は選択中の物。
    if (what.rfind("nodebeam.", 0) == 0) {
        EditorState::Op op;
        op.kind = what;
        op.args = msg.is_object() ? msg : nlohmann::json::object();
        op.args.erase("cmd");
        if ((what == "nodebeam.open" || what == "nodebeam.attach" || what == "nodebeam.detach") &&
            ed::jsonInt(msg, "index", -2) == -2) {
            const int index = selectionOf(scene, camIndex);
            if (index < 0) return true;
            op.args["index"] = index;
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- プレハブ（右クリック「プレハブを編集」と Inspector の部品一覧）----
    if (what == "prefab.open" || what == "prefab.attach" || what == "prefab.detach") {
        int index = ed::jsonInt(msg, "index", -2);
        if (index == -2) index = selectionOf(scene, camIndex);
        if (index < 0) return true;
        EditorState::Op op;
        op.kind = what;
        op.args = {{"index", index}};
        if (what == "prefab.attach") {
            op.args["name"] = ed::sanitizeEventName(
                (msg.contains("name") && msg["name"].is_string())
                    ? msg["name"].get<std::string>()
                    : std::string());
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "prefab.close") {
        EditorState::Op op;
        op.kind = what;
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "prefab.add" || what == "prefab.remove") {
        const std::string name = ed::sanitizeEventName(
            (msg.contains("name") && msg["name"].is_string())
                ? msg["name"].get<std::string>()
                : std::string());
        if (name.empty()) {
            state.setStatus("プレハブの名前は英数字と _ - だけです");
            return true;
        }
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", name}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }
    if (what == "part.add" || what == "part.set" || what == "part.remove") {
        nlohmann::json args;
        if (msg.contains("prefab") && msg["prefab"].is_string()) {
            args["prefab"] = ed::sanitizeEventName(msg["prefab"].get<std::string>());
        }
        args["part"] = ed::jsonInt(msg, "part", -1);
        for (const char* key : {"name", "type", "mesh", "position", "rotation", "size",
                                "color", "socket", "collide", "visible", "anim"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = what;
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- 車輪の部品（Inspector の「車輪」節）--------------------------------
    // vehicle.clear / vehicle.powertrain / vehicle.wheel.add / remove / set（中身は
    // Scene::applyEdit の「車輪の部品」の節）。対象は index（省略時は選択中のオブジェクト）。
    // 値は物理スレッドが型を信じない取り出し（jsonNumber など）で読むので、送られてきた
    // キーをそのまま積む。
    if (what == "vehicle.clear" || what == "vehicle.powertrain" || what == "vehicle.wheel.add" ||
        what == "vehicle.wheel.remove" || what == "vehicle.wheel.set") {
        int index = ed::jsonInt(msg, "index", -2);
        if (index == -2) index = selectionOf(scene, camIndex);
        if (index < 0) return true;
        EditorState::Op op;
        op.kind = what;
        op.args = msg;
        op.args.erase("cmd");
        op.args["index"] = index;
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- ライト -------------------------------------------------------------
    if (what == "light.add") {
        ed::LightDesc d;
        d.kind = ed::lightKindFromName(msg.value("kind", "point"), d.kind);
        if (d.kind == ed::LightKind::Sun) {
            // 平行光: 位置は光に影響しない（アイコンの置き場）。既定の太陽と
            // 喧嘩しない控えめな強さで、斜め下向きに。
            d.intensity = 50000.0;  // lux
            d.position = {0.0, 4.0, 0.0};
            d.rotation = {35.0, 30.0, 0.0};
        } else {
            // Point / Spot: カメラの正面、少し上に置く。真下向き（回転ゼロ）
            // なので、Spot はそのまま床を照らすスポットになる。
            const ed::Vec3d p = placeInFrontOf(scene, camIndex, 0.0);
            d.position = {p.x, p.y + 2.5, p.z};
            d.intensity = 300000.0;  // lm
        }
        EditorState::Op op;
        op.kind = "light.add";
        op.args = ed::toJson(ed::clampLight(d));
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "light.set") {
        const int index = msg.value("index", -1);
        if (index < 0) return true;
        // 送られてきたキーだけを積む（lightFromJson が「無いキーは今の値」）。
        nlohmann::json args;
        args["index"] = index;
        for (const char* key : {"name", "kind", "position", "rotation", "color",
                                "intensity", "falloff", "spotInnerDeg",
                                "spotOuterDeg", "shadows"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        EditorState::Op op;
        op.kind = "light.set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "light.remove") {
        EditorState::Op op;
        op.kind = "light.remove";
        op.args = {{"index", msg.value("index", -1)}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- カメラ -------------------------------------------------------------
    if (what == "camera.add" || what == "camera.remove") {
        EditorState::Op op;
        op.kind = what;
        if (what == "camera.remove") {
            op.args = {{"index", msg.value("index", -1)}};
        } else if (msg.contains("xr") && msg["xr"].is_boolean()) {
            op.args = {{"xr", msg["xr"].get<bool>()}};  // XR カメラ（一人称）として足す
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    if (what == "camera.set") {
        const int index = msg.value("index", -1);
        if (index < 0) return true;
        nlohmann::json args;
        args["index"] = index;
        for (const char* key : {"position", "rotation"}) {
            if (msg.contains(key)) args[key] = msg[key];
        }
        // XR カメラの設定（部分更新。値の検査は Scene::editXrCamera と xr::rigFromJson）。
        if (msg.contains("xr") && msg["xr"].is_object()) args["xr"] = msg["xr"];
        EditorState::Op op;
        op.kind = "camera.set";
        op.args = std::move(args);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- シミュレート設定 -------------------------------------------------
    if (what == "sim") {
        const ed::SimSettings current = state.sim();
        const ed::SimSettings next = ed::clampSim(ed::simFromJson(msg, current));

        // レート系は main の PhysicsTuning が持っている（物理ループが毎パス
        // 見る値）。System タブと同じ口に書くので、どちらから変えても同じ。
        if (next.hz != current.hz) tuning_.physicsHz.store(next.hz);
        if (next.substeps != current.substeps) {
            tuning_.substeps.store(next.substeps);
        }
        if (next.iterations != current.iterations) {
            tuning_.pendingIterations.store(next.iterations);
        }
        if (next.envelope != current.envelope) {
            tuning_.pendingEnvelope.store(next.envelope);
        }
        if (next.recovery != current.recovery) {
            tuning_.pendingRecovery.store(next.recovery);
        }

        EditorState::Op op;
        op.kind = "sim";
        op.args = ed::toJson(next);
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- ギズモ設定 -------------------------------------------------------
    // 描画とドラッグの両方が毎フレーム読むだけの値なので、キューに積まず
    // その場で入れ替える（次のフレームから効く）。
    if (what == "gizmo") {
        state.setGizmo(ed::gizmoFromJson(msg, state.gizmo()));
        return true;
    }

    // ---- 地面・環境光・描画設定・テレイン ---------------------------------
    // Inspector の World 節と「描画」節から。値の解釈（部分更新・クランプ・
    // パス検証・プリセットの展開）は物理スレッド側の適用時に行うが、キーの
    // 取り出しだけ済ませて素通しする（/input は誰でも叩けるので、JSON を
    // そのまま運ぶ他の Op と同じ流儀）。
    // テレイン（edit.terrain）も同じ。キーは /scene の terrain と同じで、
    // 加えて enabled（bool）で有無を切り替える。
    // 水面（edit.water）と流体粒子（edit.fluid）も同じ: キーは /scene の water /
    // fluid と同じで、"present": false で節ごと外す。
    // オーディオ（edit.audio.add / set / remove と edit.audiolistener）も同じ: キーは
    // /scene の audio と同じで、丸めは物理スレッドの適用時（Scene::applyAudioOp）。
    if (what == "ground" || what == "environment" || what == "render" ||
        what == "terrain" || what == "water" || what == "fluid" ||
        what == "audio.add" || what == "audio.set" || what == "audio.remove" ||
        what == "audiolistener" || what == "asset.mkdir" || what == "asset.move" ||
        what == "asset.rename" || what == "asset.refresh") {
        EditorState::Op op;
        op.kind = what;
        op.args = msg;
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- XML の直接適用 ---------------------------------------------------
    // モーダルの XML エディタから。パースは**ここ（INPUT スレッド）で検証**
    // する - 壊れた XML はキューに積まず、行番号付きの理由をステータスへ
    // 出す（適用は非同期なので、レスポンスでは返せない）。通ったテキストを
    // そのまま Op で運び、物理スレッドがもう一度パースして適用する
    // （SceneDocument を JSON に往復させるより、二度目の軽いパースの方が
    // 単純で間違いが無い）。
    if (what == "xml") {
        const std::string text = msg.value("text", std::string());
        if (text.empty() || text.size() > ed::kMaxXmlEditBytes) {
            state.setStatus(text.empty() ? "XML が空です"
                                         : "XML が大きすぎます（1MB まで）");
            return true;
        }
        ed::SceneDocument doc;
        std::string error;
        if (!ed::parseXml(text, doc, error)) {
            state.setStatus("XML が読めません: " + error);
            return true;
        }
        EditorState::Op op;
        op.kind = "xml";
        op.args = {{"text", text}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // ---- シーンファイル ---------------------------------------------------
    if (what == "save" || what == "load") {
        EditorState::Op op;
        op.kind = what;
        op.args = {{"name", msg.value("name", std::string())}};
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    // clear = 空のシーンへ。new = 空のシーンへして名前を付ける（アセットパネルの
    // 「新規シーン」。ファイルはまだ書かない - 💾 保存でその名前に書く）。
    if (what == "clear" || what == "new") {
        EditorState::Op op;
        op.kind = "clear";
        if (what == "new") {
            const std::string name =
                EditorState::sanitizeSceneName(msg.value("name", std::string()));
            if (name.empty()) {
                state.setStatus("新規シーン: 名前は英数字と _ - で付けてください");
                return true;
            }
            op.args = {{"name", name}};
        }
        op.camera = camIndex;
        state.push(std::move(op));
        return true;
    }

    LOGW("editor", "unknown command '%s'", cmd.c_str());
    return true;  // edit.* は全部ここで受け止める（他の係に回さない）
}
