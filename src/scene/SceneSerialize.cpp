// シーン文書（SceneDocument ⇄ Scene の実体）と、ブラウザ向け階層 JSON。
// 保存は document()、読込は loadDocument()、/scene は hierarchyJson()。
#include "scene/SceneInternal.h"

#include "control/ControlSignals.h"
#include "control/ControlTemplates.h"
#include "transmission/AtSignals.h"
#include "formula/FormulaText.h"
#include "terrain/TerrainBrush.h"
#include "scene/TableImport.h"
#include "scene/UiFiles.h"
#include "scene/UiJson.h"

#include <cassert>
#include <set>

using namespace chrono;
using namespace scene_detail;

namespace {

// 読めないファイルの読込の注意（ステータスの末尾に足す日本語 1 文）。label は
// 種類（"共通イベント" / "共用 UI"）。0 件なら空。
std::string unreadableFilesCaveat(const char* label, std::size_t count) {
    return countCaveat(label, count, "のファイルが読めません");
}

// 取込で足す物のうち、名前が今のシーンの物（have）と重ならず、文書の中でも初めて出る物
// だけ（文書の並びのまま）。dropEmpty = 名前の空の物も外す（計算式）。
template <class Desc>
std::vector<Desc> newNamesOnly(const std::vector<Desc>& incoming, const std::vector<Desc>& have,
                               bool dropEmpty) {
    std::set<std::string> taken;
    for (const auto& h : have) taken.insert(h.name);
    std::vector<Desc> out;
    for (const auto& d : incoming) {
        if (dropEmpty && d.name.empty()) continue;
        if (!taken.insert(d.name).second) continue;
        out.push_back(d);
    }
    return out;
}

// 文書の UI（<canvas> / <ui> / <font>）を UiState へ入れる（読込と取込の共通の道）。
// 共用 UI（file あり）は中身をファイルから入れる。読めなくても参照は残す（中身は
// 空 = 何も出ない。ファイルを戻して読み直せば元に戻る。共通イベントと同じ扱い）。
// 読めて入った共用 UI は、そのときの中身を変更の目印に覚え（uifiles::rememberBaseline。
// 保存で変わったものだけ書く = Scene::saveLibraryAssets）、読めずに入った物は前の覚えを
// 消す（目印が「読めたか」の持ち主。古い覚えが残ると読めた扱いになる）。UiState の
// 「読めなかった」の印はその後で目印から写す（uifiles::syncReadable）。取込で名前が
// 今のシーンと重なった UI・フォントは入れず（今のシーンの物が勝つ）、同じ文書の中で 2 回
// 出た UI は先のものを入れて、どちらも LOGW に出す。
// 戻り値 = ステータスの末尾に足す注意（読めなかった件数・名前の重なった件数）。
// canvasBase = 文書の Canvas 0 番が入った番号（Canvas を番号で指すノードをずらす = lightBase）。
std::string loadUiFromDocument(wizengine::UiState& ui, const ed::SceneDocument& doc,
                               wizengine::UiState::LoadMode mode,
                               wizengine::LibraryBaseline& baseline, std::size_t& canvasBase,
                               bool readFiles = true) {
    // 書き換える（ファイルの中身を入れる）のは共用 UI だけなので、それだけを写す。
    // readFiles = false は文書に入っている中身をそのまま使う（イベントでシーンを切り替えた
    // 後に元のシーンへ戻すとき。保存の目印 baseline は呼び手が入れ直す）。
    std::vector<wizengine::ui::UiAssetDesc> uiAssets = doc.uiAssets;
    std::vector<bool> readOk(uiAssets.size(), true);
    for (std::size_t i = 0; readFiles && i < uiAssets.size(); ++i) {
        auto& a = uiAssets[i];
        if (a.file.empty()) continue;
        std::string reason;
        if (!wizengine::uifiles::readSharedUi(a, reason)) {
            LOGW("scene", "shared ui '%s': %s - it shows nothing until the file is back",
                 a.name.c_str(), reason.c_str());
            readOk[i] = false;
        }
    }
    const wizengine::UiState::LoadResult got =
        ui.fromDocument(doc.canvases, uiAssets, doc.fonts, mode);
    canvasBase = got.base;
    std::size_t missing = 0;  // 入ったうちの読めなかった物
    for (std::size_t i = 0; readFiles && i < uiAssets.size(); ++i) {
        const auto& a = uiAssets[i];
        const bool entered = i < got.enteredUi.size() && got.enteredUi[i];
        if (a.file.empty() || !entered) continue;
        if (!readOk[i]) {
            ++missing;
            baseline.forget(wizengine::uifiles::kUiLibraryKind, a.name);
            continue;
        }
        wizengine::uifiles::rememberBaseline(baseline, a);
    }
    wizengine::uifiles::syncReadable(ui, baseline);
    for (const auto& n : got.duplicatedUi) {
        LOGW("scene", "ui '%s' is declared twice in the document - using the first one",
             n.c_str());
    }
    for (const auto& n : got.skippedUi) {
        LOGW("scene", "ui '%s' is already in this scene - keeping the current one (imported "
             "canvases that use it show the current contents)", n.c_str());
    }
    for (const auto& n : got.skippedFonts) {
        LOGW("scene", "font '%s' is already in this scene - keeping the current one", n.c_str());
    }
    const std::size_t skipped = got.skippedUi.size() + got.skippedFonts.size();
    return unreadableFilesCaveat("共用 UI", missing) +
           countCaveat("名前が今のシーンと重なった UI / フォント", skipped,
                       "は今のシーンの物を使います") +
           countCaveat("同じ名前で 2 回宣言した UI", got.duplicatedUi.size(), "は先の物を使います");
}

}  // namespace

std::string Scene::hierarchyJson(std::size_t cameraIndex,
                                 const std::function<void(nlohmann::json&)>& extend) {
    auto hex = [](const filament::math::float3& c) {
        auto ch = [](float v) {
            const int i = int(v * 255.0f + 0.5f);
            return i < 0 ? 0 : (i > 255 ? 255 : i);
        };
        char buf[8];
        std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", ch(c.x), ch(c.y),
                      ch(c.z));
        return std::string(buf);
    };

    nlohmann::json j;
    j["camera"] = int(cameraIndex);
    // このページから UI を選べる・編集できるか（判定の唯一の定義 editsUiFrom をそのまま送る。
    // カメラごとに違うので "ui" の写しの外に置く。ブラウザは理由の出し分けにだけ使う）。
    j["editsUi"] = editsUiFrom(cameraIndex);
    // このページに押せる UI（ボタン）があるか（同じくカメラごと = "ui" の写しの外。ブラウザは
    // シミュレート中にこれが立っている間だけホバーを送る）。
    j["uiClickable"] = ui_.clickableOnCamera(int(cameraIndex));

    // エディタ選択（種類・番号・UI の要素）は組で 1 回だけ読む（EditorState::selection。読む側は
    // 対象が今もあるかを必ず確かめる）。
    const EditorState::Selection editorSel = editor_.selection();
    const auto selKind = editorSel.kind;
    const int selIndex = editorSel.index;
    const int selSub = editorSel.sub;
    // UI の一覧と選択中の設計値はロックの前に取る（UiState の mutex_ は末端で、オブジェクトの
    // 一覧とは別の持ち主）。版と選択が前回と同じなら組み直さない（uijson::Cache）。選択が
    // 今もあるかの確かめは中で 1 回だけ（無ければ selected が null）。書き出した文字列を
    // 最後に埋める（ポーリングのたびに写し直さない）。
    const std::shared_ptr<const wizengine::uijson::Cache::Entry> uiEntry = uiJsonCache_.get(
        ui_, selKind == EditorState::SelKind::Canvas ? selIndex : -1, selSub);
    // ---- 一覧（オブジェクト・ライト・カメラ）を読まない節 ----------------------------
    // エディタの設計値（EditorState は自分のロックを持つ）と決まった表だけで組めるので、一覧の
    // ロックの外で組む（ロックの中で組むと、その間じゅう描画 = applyToRenderer と物理の編集が
    // 待つ。音のファイル・表の CSV の一覧はディスクも読む）。一覧のロックを取る前に済ませる
    // ので、ロック順（objects → editor → poses）にも掛からない。

    // オーディオ（Inspector の「オーディオソース」節・World タブの「オーディオ」節・
    // 制御器の audio:<名前> の候補）。
    j["audio"] = audioSceneJson();

    // イベントアセット（ASSETS パネルのタイル・Inspector の付け外し・
    // ノードエディタが描く）。発火回数付き: シミュレート中にどのノードが
    // 動いたかが見える（Node-RED のデバッグバッジに相当）。
    {
        nlohmann::json ev;
        ev["assets"] = nlohmann::json::array();
        const auto fires = editor_.nodeFireCounts();
        for (const auto& a : editor_.eventAssets()) {
            nlohmann::json e = ed::toJson(a);
            // 共通化したものに、ファイルへ書いていない変更があるか（タイルの *）。
            e["dirty"] = !a.file.empty() && editor_.eventAssetDirty(a.name);
            for (std::size_t k = 0; k < a.nodes.size(); ++k) {
                nlohmann::json& n = e["nodes"][k];
                const auto it = fires.find({a.name, a.nodes[k].id});
                if (it != fires.end()) n["fired"] = it->second;
                // SetUiProp が動かない理由（"" = 動く。規則は editor::uiPropNodeUnset = 実行と同じ）。
                if (a.nodes[k].kind == ed::NodeKind::SetUiProp) {
                    n["unset"] = ed::uiNodeUnsetName(ed::uiPropNodeUnset(a, a.nodes[k]));
                }
            }
            ev["assets"].push_back(std::move(e));
        }
        // シーン全体に付いているアセット（オブジェクトに付いているぶんは
        // それぞれの selected / objects 側に入る）。
        ev["world"] = editor_.worldEvents();
        // イベントライブラリ（assets/events/*.xml の名前）。アセットパネルが
        // 今のシーンに無いものを「読み込める」タイルとして出す。
        ev["library"] = editor_.eventLibrary();
        // グローバル（ライブラリ）の一覧をまとめて（アセットパネルの「グローバル」）。
        // アセットパネルのフォルダの木の版（中身は GET <prefix>/assets/tree。変わったときだけ読む）。
        j["assetTreeVersion"] = editor_.assetTreeVersion();
        j["library"] = {{"events", editor_.eventLibrary()},
                        {"formulas", editor_.formulaLibrary()},
                        {"prefabs", editor_.prefabLibrary()},
                        {"nodebeams", editor_.nodeBeamLibrary()},
                        {"meshes", editor_.meshLibrary()},
                        {"ui", editor_.uiLibrary()}};
        j["events"] = ev;
    }
    // プレハブ（ASSETS パネルの 🧩 タイル）。プレハブ編集モードの中身（prefabEdit）は一覧を
    // 読むので、下のロックの中。
    {
        nlohmann::json pf;
        pf["assets"] = nlohmann::json::array();
        for (const auto& d : editor_.prefabAssets()) {
            nlohmann::json e;
            e["name"] = d.name;
            e["parts"] = int(d.parts.size());
            e["file"] = d.file;  // 空 = ローカル、あり = グローバル（ライブラリ）
            pf["assets"].push_back(e);
        }
        j["prefabs"] = pf;
    }
    // 計算式アセット（ASSETS パネルの 🧮 タイル・ノードエディタ・式エディタが
    // 使う）。text は同じグラフを数式のテキストに起こしたもの（FormulaText.h。
    // 📝 式エディタの初期値）。
    {
        nlohmann::json f;
        f["assets"] = nlohmann::json::array();
        for (const auto& g : editor_.formulaAssets()) {
            nlohmann::json e = ed::toJson(g);
            // 式エディタで書いたものなら元のテキスト（コメント・名前付き定数つき）、
            // ノードで組んだ / 編集したものはグラフから起こし直したもの。
            e["text"] = g.source.empty() ? wizengine::formula::formulaToText(g) : g.source;
            e["fromText"] = !g.source.empty();
            e["file"] = g.file;  // 空 = ローカル、あり = グローバル（ライブラリ）
            f["assets"].push_back(std::move(e));
        }
        // 新規作成の雛形（名前・説明）。中身はサーバー（ControlTemplates.cpp）
        // だけが持つ = UI は名前を送るだけ。
        f["templates"] = nlohmann::json::array();
        for (const auto& t : wizengine::control::formulaTemplates()) {
            // text の {joint} / {body} はそのまま（相手はブラウザが選んで置き換える）。
            f["templates"].push_back(
                {{"id", t.id},
                 {"label", t.label},
                 {"hint", t.hint},
                 {"needs", t.needs},
                 {"text", wizengine::control::templateText(
                              t.id, t.needs == "joint" ? "{joint}" : "{body}")}});
        }
        // 制御器（計算式をブロック線図として回すもの）と、in / out の名前の
        // 候補を組むための量の一覧（"body:<名前>." の後ろに付く）。
        f["controllers"] = nlohmann::json::array();
        for (const auto& c : editor_.controllers()) f["controllers"].push_back(ed::toJson(c));
        f["params"] = nlohmann::json::array();
        for (const auto& p : editor_.params()) f["params"].push_back(ed::toJson(p));
        f["charts"] = nlohmann::json::array();
        for (const auto& c : editor_.charts()) f["charts"].push_back(ed::toJson(c));
        // 表（CSV）。読み込んだ結果（行数・列名・エラー）は control.tables。
        f["tables"] = nlohmann::json::array();
        for (const auto& t : editor_.tables()) f["tables"].push_back(ed::toJson(t));
        // 制御盤で選べる CSV（assets/ の下。表の無いシーンでは探さない）。
        if (!f["tables"].empty()) f["tableFiles"] = wizengine::tableimport::listFiles();
        {
            namespace ctl = wizengine::control;
            nlohmann::json q;
            q["body"] = ctl::sensorQuantities(ctl::Source::Body);
            q["joint"] = ctl::sensorQuantities(ctl::Source::Joint);
            q["vehicle"] = ctl::sensorQuantities(ctl::Source::Vehicle);
            q["shaft"] = ctl::sensorQuantities(ctl::Source::Shaft);
            q["air"] = ctl::sensorQuantities(ctl::Source::Air);
            q["gravity"] = ctl::sensorQuantities(ctl::Source::Gravity);
            q["view"] = ctl::sensorQuantities(ctl::Source::View);
            q["hand"] = ctl::sensorQuantities(ctl::Source::Hand);
            f["sensors"] = q;
            q.erase("view");  // 読むだけ
            q.erase("hand");
            q["body"] = ctl::actuatorQuantities(ctl::Source::Body);
            q["joint"] = ctl::actuatorQuantities(ctl::Source::Joint);
            q["vehicle"] = ctl::actuatorQuantities(ctl::Source::Vehicle);
            q["shaft"] = ctl::actuatorQuantities(ctl::Source::Shaft);
            q["emitter"] = ctl::actuatorQuantities(ctl::Source::Emitter);
            q["audio"] = ctl::actuatorQuantities(ctl::Source::Audio);
            q["trans"] = ctl::actuatorQuantities(ctl::Source::Transmission);
            q["air"] = ctl::actuatorQuantities(ctl::Source::Air);
            q["gravity"] = ctl::actuatorQuantities(ctl::Source::Gravity);
            q["contact"] = ctl::actuatorQuantities(ctl::Source::Contact);
            f["actuators"] = q;
            f["sensors"]["trans"] = ctl::sensorQuantities(ctl::Source::Transmission);
            // AT の名前と、要素・軸ごとの量（torque_A など）を含む読める量の一覧。
            f["transmissions"] = nlohmann::json::array();
            for (const auto& t : editor_.transmissions()) {
                nlohmann::json e;
                e["name"] = t.name;
                e["sensors"] = wizengine::transmission::atSensorNames(t);
                f["transmissions"].push_back(std::move(e));
            }
        }
        j["formulas"] = f;
    }

    // ここからライト・カメラ有効フラグ・オブジェクト一覧を読むのでロックする
    // （物理スレッドが追加・削除している最中かもしれない）。ロック順は
    // objects → editor → poses の一方向（CLAUDE.md の規約）。
    std::unique_lock<std::mutex> lk(objectsMutex_);

    // Cameras, with what each one currently holds. 無効（削除済み）スロットも
    // active=false で送る: ブラウザ側が一覧から隠す判断に使う。
    for (std::size_t c = 0; c < cameras_.size(); ++c) {
        nlohmann::json e;
        e["index"] = int(c);
        e["color"] = hex(cameraColor(c));
        e["active"] = camerasActive_[c] != 0;
        const std::size_t sel = controllers_[c]->selected();
        e["selected"] = (sel == BoxController::kNone) ? -1 : int(sel);
        // XR カメラ（一人称）: 設計値と、ブラウザが WASD を運転と移動のどちらに使うかの
        // 判断（物に載っていれば運転）に要る載る物。
        if (cameras_[c]->isXr()) {
            const CameraObject::XrDesign d = cameras_[c]->xrDesign();
            nlohmann::json x = wizengine::xr::toJson(d.rig);
            x["body"] = d.body;
            e["xr"] = x;
        }
        j["cameras"].push_back(e);
    }

    // Lights。エディタで選ぶ・編集するので、設計値を番号付きで送る。
    j["lights"] = nlohmann::json::array();
    for (std::size_t i = 0; i < lights_.size(); ++i) {
        if (!lights_[i].alive) continue;  // 削除済みは出さない（番号は空く）
        nlohmann::json e = ed::toJson(lights_[i].desc);
        e["index"] = int(i);
        j["lights"].push_back(e);
    }

    // ---- エディタ選択（ライト / カメラ / UI）------------------------------
    // オブジェクトの選択（下の "selected"）とは別枠。UI はこちらが立っていれば
    // ライト / カメラのインスペクタを出す。
    {
        nlohmann::json s;
        // 地面 / テレイン / UI は消えた瞬間（別スレッドの読込など）に食い違いうる
        // ので、無いものを選んでいたら none として返す。
        const bool groundSel =
            selKind == EditorState::SelKind::Ground && ground_.enabled;
        const bool terrainSel =
            selKind == EditorState::SelKind::Terrain && hasTerrain_;
        const bool waterSel = selKind == EditorState::SelKind::Water && editor_.hasWater();
        const bool fluidSel = selKind == EditorState::SelKind::Fluid && editor_.hasFluid();
        // UI の一覧（Scene タブの階層）と選択中の設計値（Inspector）と欄の形。
        const bool canvasSel = uiEntry->selected;
        s["kind"] = selKind == EditorState::SelKind::Light    ? "light"
                    : selKind == EditorState::SelKind::Camera ? "camera"
                    : selKind == EditorState::SelKind::Part   ? "part"
                    : selKind == EditorState::SelKind::Node   ? "node"
                    : groundSel                               ? "ground"
                    : terrainSel                              ? "terrain"
                    : waterSel                                ? "water"
                    : fluidSel                                ? "fluid"
                    : canvasSel                               ? "canvas"
                                                              : "none";
        s["index"] = selIndex;
        s["sub"] = selSub;
        j["editorSel"] = s;
        if (selKind == EditorState::SelKind::Light && selIndex >= 0 &&
            std::size_t(selIndex) < lights_.size() &&
            lights_[std::size_t(selIndex)].alive) {
            nlohmann::json d = ed::toJson(lights_[std::size_t(selIndex)].desc);
            d["index"] = selIndex;
            j["selectedLight"] = d;
        }
        if (selKind == EditorState::SelKind::Camera && selIndex >= 0 &&
            std::size_t(selIndex) < cameras_.size() &&
            camerasActive_[std::size_t(selIndex)] != 0) {
            ed::Vec3d pos, rot;
            cameraEditPose(std::size_t(selIndex), pos, rot);
            nlohmann::json d;
            d["index"] = selIndex;
            d["position"] = ed::toJson(pos);
            d["rotation"] = ed::toJson(rot);
            d["radius"] = cameras_[std::size_t(selIndex)]->radius();
            const CameraObject& sc = *cameras_[std::size_t(selIndex)];
            if (sc.isXr()) {
                const CameraObject::XrDesign xd = sc.xrDesign();
                nlohmann::json x = wizengine::xr::toJson(xd.rig);
                x["body"] = xd.body;
                // 実行状態（歩いた後の足元）。「今の位置を設計にする」の目安。
                const wizengine::xr::RigState s = sc.xrState();
                x["runtime"] = {{"x", s.pos.x}, {"y", s.pos.y}, {"z", s.pos.z}};
                d["xr"] = x;
            }
            j["selectedCamera"] = d;
        }
    }

    // Objects. Positions come from the shared pose snapshot, so this never
    // touches the physics world from the HTTP thread.
    std::vector<BodyTransform> poses;
    std::vector<BodyStat> stats;
    std::vector<std::vector<float>> softNodes;  // 四面体のソフトボディの頂点（v46）
    std::vector<std::uint8_t> kinNow;           // 今キネマティックの印（姿勢と同じ刻みの写し）
    {
        std::lock_guard<std::mutex> pl(poseMutex_);
        poses = latestPoses_;
        kinNow = latestKinematic_;
        stats = latestStats_;
        softNodes.resize(latestSoft_.size());
        for (std::size_t i = 0; i < latestSoft_.size() && i < boxes_.size(); ++i) {
            if (boxes_[i].desc.hasSoft && boxes_[i].desc.soft.isTetra()) softNodes[i] = latestSoft_[i];
        }
        // この姿勢のシミュレーション時刻。/stats の simTime を別に読むと 1 往復
        // ぶんずれるので、外から測るときはこちらを使う。
        j["poseTime"] = latestPoseTime_;
    }

    // ---- エディタの状態 --------------------------------------------------
    // モード・ジョイント・設定・保存ファイル一覧。ブラウザはこれ 1 本で
    // サイドバー全体を描ける。
    j["mode"] = ed::modeName(editor_.mode());
    j["editorCam"] = int(editorCamera());
    if (solid_.index >= 0) j["solid"] = solid_.info;
    // エディタ機能を使えるか（Window モードは false = ブラウザは制御盤だけを出す）。
    j["editorEnabled"] = sys_.editorEnabled;
    j["sim"] = ed::toJson(editor_.sim());
    // いまの空気（気象条件から出した密度・スクリプトの上書き込み。World タブの表示用）。
    j["air"] = airJson();
    // いまの物理の系（バックエンド / 接触の解き方）と、Core を要した理由。
    // このビルドが持つ B の機能も送る（UI が選択肢を灰色にする）。
    j["engine"] = physics_.backendName();
    j["contact"] = physics_.contactName();
    j["engineNote"] = backendNote();
    j["solverUsed"] = physics_.solverName();
    {
        const PhysicsFeatures f = physicsFeatures();
        j["features"] = {{"multicore", multicoreAvailable()},
                         {"fea", f.fea},
                         {"loads", f.loads},
                         {"directSolvers", f.directSolvers},
                         {"pardiso", f.pardiso},
                         {"mumps", f.mumps},
                         {"modal", f.modal},
                         {"fluid", f.fluid},
                         {"parsers", wizengine::importAvailable()}};
    }
    // 入力欄の範囲（UI が data-limit / data-limit-max の欄の min / max に入れる）。
    // 値の持ち主は ed::kRoughnessMin（EditorTypes.h）とテレインの筆の
    // terrain::kBrush*（TerrainBrush.h、丸めは clampBrush）で、ここは送るだけ。
    j["limits"] = {{"roughnessMin", ed::kRoughnessMin},
                   {"brushRadiusMin", wizengine::terrain::kBrushMinRadius},
                   {"brushRadiusMax", wizengine::terrain::kBrushMaxRadius},
                   {"brushStrengthMin", wizengine::terrain::kBrushMinStrength},
                   {"brushStrengthMax", wizengine::terrain::kBrushMaxStrength},
                   {"brushDensityMin", wizengine::terrain::kBrushMinDensity},
                   {"brushDensityMax", wizengine::terrain::kBrushMaxDensity},
                   {"brushSpacingMin", wizengine::terrain::kBrushMinSpacing},
                   {"brushSpacingMax", wizengine::terrain::kBrushMaxSpacing},
                   {"brushScaleJitterMin", wizengine::terrain::kBrushMinScaleJitter},
                   {"brushScaleJitterMax", wizengine::terrain::kBrushMaxScaleJitter}};
    j["modal"] = modalFrequencies();
    j["gizmo"] = ed::toJson(editor_.gizmo());
    j["statusSeq"] = editor_.statusSeq();  // status より先に読む（EditorState.h）
    j["status"] = editor_.status();
    j["sceneFile"] = editor_.sceneFile();
    for (const auto& f : editor_.sceneFiles()) j["files"].push_back(f);
    // メッシュアセット（文書の <asset>）。アセットパネルのタイルと
    // Inspector の「Model (名前)」表示が使う。
    j["meshes"] = nlohmann::json::array();
    for (const auto& m : meshes_) j["meshes"].push_back(ed::toJson(m.desc));
    // 地面と環境光（Inspector の World 節が編集する）。
    j["ground"] = ed::toJson(ground_);
    j["environment"] = ed::toJson(environment_);
    // テレイン（World 節の Terrain 欄とアセットパネルのタイル）。
    j.update(terrainJson());
    j["terrainDeform"] = deformTerrainJson();  // 掘れる地面（v34）。無ければ null
    j["shafts"] = shaftsJson();                // シャフト網（v35）。無ければ null
    // 描画設定（Inspector の「描画」節）。文書の <visual> と同じ値。
    j["render"] = ed::toJson(render_);
    j["objects"] = nlohmann::json::array();
    j["joints"] = nlohmann::json::array();
    {
        const auto joints = editor_.joints();
        // 計測値（反力・破断）。ロック順 objects → editor → poses のまま。
        const std::vector<JointStat> stats = jointStats();
        for (std::size_t i = 0; i < joints.size(); ++i) {
            nlohmann::json e = ed::toJson(joints[i]);
            e["index"] = int(i);
            if (i < stats.size()) {
                e["force"] = stats[i].force;
                e["torque"] = stats[i].torque;
                e["broken"] = stats[i].broken;
                if (stats[i].measured && j["mode"] == "simulate") {
                    const auto evaluate = [&](int id, const char* key) {
                        if (id < 0 || std::size_t(id) >= boxes_.size() || !boxes_[id].alive) return;
                        const auto& st = boxes_[id].desc.strength;
                        if (!st.valid()) return;
                        const double stress = st.equivalentMPa(stats[i].force, stats[i].torque);
                        if (!std::isfinite(stress)) return;
                        e[key]["equivalentMPa"] = stress;
                        if (stress > 0) e[key]["safetyFactor"] = st.yieldMPa / stress;
                    };
                    evaluate(joints[i].bodyA, "strengthA");
                    evaluate(joints[i].bodyB, "strengthB");
                }
            }
            j["joints"].push_back(e);
        }
    }
    // 直前のステップが作った接触（外からの計測・検証用）。番号はオブジェクト
    // 番号で、地面とテレインは -1。接触が無いステップでは空の配列。
    j["contacts"] = nlohmann::json::array();
    for (const ContactStat& c : contactStats()) {
        nlohmann::json e;
        e["a"] = c.a;
        e["b"] = c.b;
        e["force"] = c.force;
        e["normalForce"] = c.normalForce;
        e["nx"] = c.nx;
        e["ny"] = c.ny;
        e["nz"] = c.nz;
        e["depth"] = c.depth;
        j["contacts"].push_back(std::move(e));
    }
    // ケーブル（FEA）。張力はシミュレート中だけ（端の拘束の反力）。
    j["cables"] = nlohmann::json::array();
    {
        const auto cables = editor_.cables();
        std::vector<double> tension;
        {
            std::lock_guard<std::mutex> pl(poseMutex_);
            tension = cableTension_;
        }
        for (std::size_t i = 0; i < cables.size(); ++i) {
            nlohmann::json e = ed::toJson(cables[i]);
            e["index"] = int(i);
            if (i < tension.size()) e["tension"] = tension[i];
            j["cables"].push_back(e);
        }
    }

    // 水面と流体粒子（World タブの「流体」節）と、流体粒子を作った結果。
    j.update(fluidJson());
    // パーティクルのエミッタ（見た目だけ。制御器の emitter:<名前>.rate の候補）。
    j["emitters"] = nlohmann::json::array();
    {
        const auto emitters = editor_.emitters();
        for (std::size_t i = 0; i < emitters.size(); ++i) {
            nlohmann::json e = ed::toJson(emitters[i]);
            e["index"] = int(i);
            j["emitters"].push_back(e);
        }
    }
    // 布（見た目だけ。編集は 📄 XML）。
    j["cloths"] = nlohmann::json::array();
    {
        const auto cloths = editor_.cloths();
        for (std::size_t i = 0; i < cloths.size(); ++i) {
            nlohmann::json c = ed::toJson(cloths[i]);
            c["index"] = int(i);
            j["cloths"].push_back(c);
        }
    }
    // プレハブ編集モードの中身（Inspector の部品一覧・映像ヘッダーの表示）。タイルの一覧
    // （prefabs）はロックの前に組んである。
    {
        const int obj = editor_.prefabEditObject();
        if (obj >= 0 && std::size_t(obj) < boxes_.size() && boxes_[std::size_t(obj)].alive) {
            const ed::BodyDesc& d = boxes_[std::size_t(obj)].desc;
            nlohmann::json e;
            e["index"] = obj;
            e["name"] = d.prefab;
            e["objectName"] = d.name;
            e["vehicle"] = d.hasVehicle;
            // ソケットに選べる車輪の名前（"wheel:<名前>"）。
            e["wheels"] = nlohmann::json::array();
            for (const auto& w : d.vehicle.wheels) e["wheels"].push_back(w.name);
            ed::PrefabDesc pd;
            if (editor_.prefabAsset(d.prefab, pd)) e["parts"] = ed::toJson(pd)["parts"];
            else e["parts"] = nlohmann::json::array();
            j["prefabEdit"] = e;
        }
    }
    // ノード＆ビーム構造（アセットパネルの 🕸 タイル）と、構造編集モードの中身。
    nodeBeamJson(j);

    // Who (if anyone) is holding each object, so the list can colour it.
    std::vector<int> heldBy(boxes_.size(), -1);
    for (std::size_t c = 0; c < controllers_.size(); ++c) {
        const std::size_t sel = controllers_[c]->selected();
        if (sel < heldBy.size()) heldBy[sel] = int(c);
    }
    int alive = 0;
    for (std::size_t i = 0; i < boxes_.size() && i < poses.size(); ++i) {
        if (!boxes_[i].alive) continue;  // 削除済みは出さない（番号は空く）
        ++alive;
        nlohmann::json e;
        e["index"] = int(i);
        e["x"] = poses[i].px;
        e["y"] = poses[i].py;
        e["z"] = poses[i].pz;
        // 向き（単位四元数）。回っていない物のほうが多いので、恒等（1,0,0,0）の
        // ときは送らない（名前・イベントと同じ扱い。読む側は無ければ恒等とみなす）。
        if (poses[i].qw != 1.0 || poses[i].qx != 0.0 || poses[i].qy != 0.0 || poses[i].qz != 0.0) {
            e["qw"] = poses[i].qw;
            e["qx"] = poses[i].qx;
            e["qy"] = poses[i].qy;
            e["qz"] = poses[i].qz;
        }
        e["heldBy"] = heldBy[i];
        // 階層一覧の右の列（重さ kg・速さ m/s）。
        if (i < stats.size()) {
            e["mass"] = stats[i].mass;
            e["speed"] = stats[i].speed;
        }
        e["shape"] = ed::shapeName(boxes_[i].desc.shape);
        if (boxes_[i].desc.fixed) e["fixed"] = true;
        if (boxes_[i].desc.kinematic) e["kinematic"] = true;
        // 実行中の状態（シミュレート中に今キネマティックか）。文書の kinematic とは別に、
        // 制御器が途中で固めた物も含む。立っている物だけ送る。
        if (i < kinNow.size() && kinNow[i]) e["kinematicNow"] = true;
        // 名前は付けた物だけ送る（512個ぶんの既定名を毎回運ぶのは無駄）。
        if (!boxes_[i].desc.name.empty()) e["name"] = boxes_[i].desc.name;
        // 付いているイベントアセット（階層一覧の ⚡ バッジ）。付いていない
        // 物のほうが多いので、あるときだけ送る。
        if (!boxes_[i].desc.events.empty()) e["events"] = boxes_[i].desc.events;
        if (!boxes_[i].desc.prefab.empty()) e["prefab"] = boxes_[i].desc.prefab;
        if (boxes_[i].desc.hasVehicle) e["vehicle"] = true;
        if (boxes_[i].desc.hasSoft) e["soft"] = true;  // 階層一覧の 🫧
        // 四面体のソフトボディは頂点のワールドの位置も（3 個で 1 点、作ったときの頂点の順）。
        if (i < softNodes.size() && !softNodes[i].empty()) e["nodes"] = softNodes[i];
        if (!boxes_[i].desc.nodebeam.empty()) e["nodebeam"] = boxes_[i].desc.nodebeam;  // 🕸
        j["objects"].push_back(e);
    }
    j["aliveCount"] = alive;

    // インスペクタ用に、このカメラが選んでいる物だけ設計値を丸ごと送る。
    const std::size_t sel = controllers_[cameraIndex]->selected();
    if (sel < boxes_.size() && boxes_[sel].alive) {
        nlohmann::json d = ed::toJson(boxes_[sel].desc);
        d["index"] = int(sel);
        // 車輪の部品（Inspector の「車輪」節）: 車輪ごとの要点と、駆動系の有無。
        {
            const auto& v = boxes_[sel].desc.vehicle;
            nlohmann::json wheels = nlohmann::json::array();
            for (const auto& w : v.wheels) {
                wheels.push_back({{"name", w.name},
                                  {"pos", {{"x", w.x}, {"y", w.y}, {"z", w.z}}},
                                  {"steer", w.steerDeg},
                                  {"driven", w.driven},
                                  {"group", w.group},
                                  {"brake", w.brakeTorque},
                                  {"handbrake", w.handbrakeTorque},
                                  {"radius", w.tire.radius},
                                  {"width", w.tire.width},
                                  {"soft", w.tire.soft},
                                  {"stiffness", w.tire.stiffness},
                                  {"pressure", w.tire.pressure}});
            }
            d["vehicleWheels"] = wheels;
            d["vehiclePowertrain"] = v.hasPowertrain;
            d["vehicleAntiRolls"] = int(v.antiRolls.size());
        }
        // ソフトボディなら実際の粒子数・ばね数（Inspector の説明に出す）。
        if (boxes_[sel].lattice) {
            d["softParticles"] = int(boxes_[sel].lattice->particleCount());
            d["softSprings"] = int(boxes_[sel].lattice->springs.size());
        }
        if (sel < poses.size()) {
            d["px"] = poses[sel].px;
            d["py"] = poses[sel].py;
            d["pz"] = poses[sel].pz;
        }
        j["selected"] = d;
    }
    // "ui" は前に書き出した文字列をそのまま足す。前提: j は camera などを持つ空でない object で、
    // "ui" をまだ持たない（書き出した末尾の '}' の前に ,"ui":… を差し込む）。
    assert(j.is_object() && !j.empty() && !j.contains("ui"));
    // 文字列への書き出しは一覧のロックの外で（j はもう写しだけを持つ）。ロックの中で
    // 書き出すと、ポーリングのたびにその間じゅう描画（applyToRenderer）が待つ。
    lk.unlock();
    // 呼び手が足す項目（main の paths / busy / ai / control）。書き出す前に足すので、
    // 書き出した文字列を解析し直さずに済む。一覧のロックの外で呼ぶ。"ui" は足さない約束。
    if (extend) {
        extend(j);
        assert(j.is_object() && !j.contains("ui"));
    }
    std::string out = wizengine::jsonDumpLenient(j);
    assert(!out.empty() && out.back() == '}');
    out.insert(out.size() - 1, ",\"ui\":" + uiEntry->text);
    return out;
}

// シーンの今の中身を文書にする。保存されるのはこれを XML にしたもので、
// ブラウザ API（/scene の JSON）とは別物 - あちらは「今どう見えているか」、
// こちらは「何を設計したか」。オブジェクト一覧のロックを取るので HTTP
// スレッドから呼んでもよい（ロック順は objects -> editor）。
ed::SceneDocument Scene::document() {
    std::lock_guard<std::mutex> lk(objectsMutex_);

    ed::SceneDocument doc;
    doc.model = editor_.sceneFile();
    doc.sim = editor_.sim();
    doc.hasSim = true;

    // メッシュアセット（<asset> 節）。オブジェクトから参照されていなくても
    // 宣言は文書の一部としてそのまま書く（作業途中のシーンで消えると困る）。
    for (const auto& m : meshes_) doc.meshes.push_back(m.desc);

    doc.ground = ground_;
    doc.hasGround = true;
    doc.environment = environment_;
    doc.hasEnvironment = true;
    doc.render = render_;
    doc.hasVisual = true;
    doc.marks = editor_.gizmo().marks;
    // テレイン。無ければ節を書かない（hasTerrain = false = 読み戻しても無し）。
    doc.hasTerrain = hasTerrain_;
    if (hasTerrain_) doc.terrain = terrain_;

    // ライト（削除済みは詰める。イベントノードがライト番号を参照するので、
    // オブジェクトと同じく詰めた先への対応表を持つ）。
    std::vector<int> lightRemap(lights_.size(), -1);
    {
        int nextLight = 0;
        for (std::size_t i = 0; i < lights_.size(); ++i) {
            if (!lights_[i].alive) continue;
            lightRemap[i] = nextLight++;
            doc.lights.push_back(lights_[i].desc);
        }
    }
    doc.hasLights = true;

    // カメラ（全スロット、姿勢と有効フラグ。スロット番号 = 配列位置）。XR カメラの
    // 載る物の番号は、下で物の番号を詰めた後に付け替える。
    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        doc.cameras.push_back(cameraPose(i));
    }
    doc.hasCameras = true;

    // オブジェクト。保存では番号を詰めるので、ジョイントとイベントノードの
    // 参照も詰めた番号へ付け替える。
    std::vector<int> remap(boxes_.size(), -1);
    int next = 0;
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (!boxes_[i].alive) continue;
        remap[i] = next++;
        doc.bodies.push_back(boxes_[i].desc);
    }
    // 番号を詰めた先へ付け替える（唯一の手順。table = 詰めた対応表）。負の番号の意味
    // （地面・自分・何でも・明示しない）は保ち、消えた物を指していれば false（呼び手がその
    // ジョイント / ノードを書かない、または「何でも」などへ倒す）。
    auto fixBy = [](const std::vector<int>& table, int& ref) {
        if (ref < 0) return true;
        if (std::size_t(ref) >= table.size() || table[std::size_t(ref)] < 0) return false;
        ref = table[std::size_t(ref)];
        return true;
    };

    // ジョイントも番号で参照される（onJointBreak / setMotor）ので、端点が
    // 消えて落ちたぶんを詰めた対応表を作る。
    const auto allJoints = editor_.joints();
    std::vector<int> jointRemap(allJoints.size(), -1);
    for (std::size_t k = 0; k < allJoints.size(); ++k) {
        ed::JointDesc copy = allJoints[k];
        if (!fixBy(remap, copy.bodyA) || !fixBy(remap, copy.bodyB)) continue;
        jointRemap[k] = int(doc.joints.size());
        doc.joints.push_back(copy);
    }
    // ケーブル。端の物が消えていたら固定点（-1）にする（アンカーは残る）。
    for (const auto& cIn : editor_.cables()) {
        ed::CableDesc c = cIn;
        auto fix = [&](int& ref) {
            if (ref < 0) return;  // 地面 / 自由端はそのまま
            ref = (std::size_t(ref) < remap.size() && remap[std::size_t(ref)] >= 0)
                      ? remap[std::size_t(ref)]
                      : -1;
        };
        fix(c.bodyA);
        fix(c.bodyB);
        doc.cables.push_back(c);
    }
    // 水面と流体粒子（単一要素。番号を持たないので付け替えは無い）。
    doc.shafts = editor_.shafts();  // シャフト網（v35。名前で引くので付け替えは無い）
    doc.hasWater = editor_.hasWater();
    doc.water = editor_.water();
    doc.hasFluid = editor_.hasFluid();
    doc.fluid = editor_.fluid();
    // パーティクルのエミッタ。付け先が消えていたらワールド（-1）に付け替える。
    for (const auto& mIn : editor_.emitters()) {
        ed::EmitterDesc m = mIn;
        if (m.body >= 0) {
            m.body = (std::size_t(m.body) < remap.size() && remap[std::size_t(m.body)] >= 0)
                         ? remap[std::size_t(m.body)]
                         : -1;
        }
        doc.emitters.push_back(m);
    }
    // 布も同じ（付け先が消えていたらワールドへ）。
    for (const auto& cIn : editor_.cloths()) {
        ed::ClothDesc c = cIn;
        if (c.body >= 0) {
            c.body = (std::size_t(c.body) < remap.size() && remap[std::size_t(c.body)] >= 0)
                         ? remap[std::size_t(c.body)]
                         : -1;
        }
        doc.cloths.push_back(c);
    }
    // オーディオ: 音源の付け先・耳の付け先が消えていたらワールド / カメラ（-1）にする。
    {
        auto remapBody = [&](int b) {
            if (b < 0) return -1;
            return (std::size_t(b) < remap.size() && remap[std::size_t(b)] >= 0)
                       ? remap[std::size_t(b)]
                       : -1;
        };
        for (auto a : editor_.audioSources()) {
            a.body = remapBody(a.body);
            doc.audioSources.push_back(a);
        }
        doc.hasAudioListener = editor_.hasAudioListener();
        doc.audioListener = editor_.audioListener();
        doc.audioListener.body = remapBody(doc.audioListener.body);
        // XR カメラの載る物も詰めた番号へ（消えた物なら -1 = ワールド）。
        for (auto& c : doc.cameras) {
            if (c.xr) c.xrBody = remapBody(c.xrBody);
        }
    }

    // ---- イベントアセット --------------------------------------------------
    // 中身（ノード）はそのまま。ノードの対象番号だけ詰めた番号へ付け替える
    // （オブジェクト / ライト。カメラはスロット固定なのでそのまま）。対象が
    // 消えているノードは pruneGraphForRemoved が落としているはずだが、二重の
    // 安全でここでも弾き、落ちたノードに繋がるワイヤーも書かない。
    {
        // UI（UiState のロックは末端 = objects → editor の後に取ってよい）。Canvas の番号の
        // 付け替え表は、Canvas を番号で指すノード（OnUiClick / SetUiProp）が使う。
        const std::vector<int> canvasRemap = ui_.toDocument(doc);
        for (const auto& assetIn : editor_.eventAssets()) {
            ed::EventAssetDesc asset;
            asset.name = assetIn.name;
            asset.file = assetIn.file;  // 共通化したものは参照として書く
            std::set<int> kept;
            for (const auto& nIn : assetIn.nodes) {
                ed::NodeDesc n = nIn;
                const ed::NodeTargetKind tk = ed::nodeTargetKind(n.kind);
                bool ok = true;
                if (tk == ed::NodeTargetKind::Object) ok = fixBy(remap, n.target);
                if (tk == ed::NodeTargetKind::Light) ok = fixBy(lightRemap, n.target);
                if (tk == ed::NodeTargetKind::Joint) ok = fixBy(jointRemap, n.target);
                if (tk == ed::NodeTargetKind::Canvas) ok = fixBy(canvasRemap, n.target);
                if (ok && ed::nodeOtherIsObject(n.kind)) {
                    if (n.kind == ed::NodeKind::OnCollision) {
                        if (!fixBy(remap, n.other)) n.other = -2;  // 相手だけ消: 何でも
                    } else if (!fixBy(remap, n.other)) {
                        n.other = -1;  // 注視先だけ消: 文脈の物を見る
                    }
                }
                if (!ok) continue;
                kept.insert(n.id);
                asset.nodes.push_back(n);
            }
            for (const auto& w : assetIn.wires) {
                if (kept.count(w.from) && kept.count(w.to)) {
                    asset.wires.push_back(w);
                }
            }
            doc.eventAssets.push_back(std::move(asset));
        }
        doc.worldEvents = editor_.worldEvents();
        doc.hasEvents = true;
    }
    doc.formulas = editor_.formulaAssets();
    doc.prefabs = editor_.prefabAssets();
    doc.nodebeams = editor_.nodeBeamAssets();
    doc.controllers = editor_.controllers();
    doc.params = editor_.params();
    doc.charts = editor_.charts();
    doc.tables = editor_.tables();
    doc.transmissions = editor_.transmissions();
    doc.jumps = editor_.jumps();
    return doc;
}

std::string Scene::documentXml() {
    return ed::toXmlText(document());
}

std::string Scene::loadStatusSuffix(std::size_t warnCount) {
    std::string out = warningCountCaveat("警告", warnCount);
    out += loadCaveat_;
    loadCaveat_.clear();
    out += terrainCombineCaveat(true);
    return out;
}

void Scene::loadDocument(const ed::SceneDocument& doc, bool keepSameTerrain) {
    // 読込の注意の箱を空にするのはここだけ（書く側 = 計算式 / プレハブ・テレイン・
    // 共通イベント・共用 UI は足すだけ）。
    loadCaveat_.clear();
    // 利用者が別の中身を読んだ（読込・XML の適用）= イベントで切り替える前のシーンへは
    // もう戻らない。頼まれていた切り替えとフェードの暗転も捨てる。切り替え / 戻しそのもの
    // （SceneSwitch.cpp）は戻り先とフェードを保つ。
    if (!sceneSwitching_) {
        switchReturn_.reset();
        cancelSceneTransition();
    }
    // いま在るものを全部畳んでから作り直す。番号は 0 から振り直されるので、
    // 掴んでいる選択も落とす。
    removeAllCables();
    physics_.removeAllJoints();
    editor_.setJoints({});
    editor_.setCables({});
    editor_.setEmitters({});
    editor_.setCloths({});
    editor_.setAudioSources({});
    for (std::size_t i = 0; i < boxes_.size(); ++i) destroyObject(i);
    for (auto& c : controllers_) c->setSelected(BoxController::kNone);
    editor_.clearSel();
    // シミュレート設定は、すぐ下の系の作り直しより先に入れる: 接触エンベロープは形を作る
    // ときの値が残るので、後から入れると地面だけ前のシーンの値のままになる。
    if (doc.hasSim) editor_.setSim(ed::clampSim(doc.sim));
    // 消えた席を一覧と物理の名簿から外す（番号はここで 0 から振り直しになる）。
    compactObjects();

    // メッシュアセットのカタログを文書のもので置き換える。Renderer 側の
    // 原型はパスでキャッシュされているので、同じファイルを使う文書へ
    // 読み替えても再ロードは起きない（凸包は次に使うときに読み直す）。
    {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        meshes_.clear();
        for (const auto& m : doc.meshes) {
            MeshAsset a;
            a.desc = m;
            meshes_.push_back(std::move(a));
        }
    }

    // 地面と環境光もシーンの一部。節を持たない文書は既定値へ戻す
    // （ライト・カメラと同じ扱い）。
    setGroundAndEnvironment(
        doc.hasGround ? doc.ground : ed::GroundDesc{},
        doc.hasEnvironment ? doc.environment : ed::EnvironmentDesc{});
    // 描画設定（<visual>）も同じ。書いていない文書は既定値 = 従来の絵。
    setRenderDesc(doc.hasVisual ? doc.render : ed::RenderDesc{});
    editor_.setViewMarks(doc.marks);

    // ライト。文書がライトを 1 つも持たなければ初期構成へ戻す（旧 v1 の保存や、
    // 手で書いた最小の XML）。読み込んだシーンが保存時と同じ見た目になるのが
    // 原則で、ライトを書いていない文書は「指定なし」とみなす。
    // 前のライトは全部消して席も外す（compactLights）ので、文書のライト番号はそのまま
    // 一覧の番号になる。ライトを参照するイベントノードをずらす lightBase は、席を外せ
    // なかったとき（起きない想定）の保険として、消した後の一覧の長さを使う。
    {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        for (auto& l : lights_) l.alive = false;  // 実体の片付けは syncLights
    }
    compactLights();
    const std::size_t lightBase = lights_.size();
    if (doc.hasLights) {
        for (const auto& l : doc.lights) createLight(l);
    } else {
        resetLightsToDefaults();
    }

    // カメラ。配列位置 = スロット番号。持たない文書は初期構成へ。
    if (doc.hasCameras) {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        for (std::size_t i = 0; i < cameras_.size(); ++i) {
            if (i >= doc.cameras.size()) {
                camerasActive_[i] = 0;
                cameras_[i]->setXr(false);  // 前のシーンの XR を予備のスロットに残さない
                continue;
            }
            ed::CameraPose p = doc.cameras[i];
            // XR カメラの載る物は今回足した物の先頭（base）からの番号。物はこの後で
            // 足すので、base はここで先に数える（下の base と同じ値）。
            if (p.xr && p.xrBody >= 0) p.xrBody += int(boxes_.size());
            applyCameraPose(i, p);
            camerasActive_[i] = p.active ? 1 : 0;
        }
        camerasActive_[editorCamera()] = 1;  // エディタカメラは常に居る
    } else {
        resetCamerasToDefaults();
    }

    if (doc.hasSim) applySimSettings();  // 値は上（compactObjects の前）で入れた

    const std::size_t base = boxes_.size();  // 追加ぶんの先頭番号
    {
        // グローバル（ライブラリ）の計算式・プレハブは中身をファイルから入れる
        // （読めなければ空のまま参照を残す。イベントの共通化と同じ扱い）。
        // 切り替える前のシーンへ戻すとき（loadKeepsLibraries_）は文書の中身をそのまま
        // 使う = 保存していない編集を失わない（目印は restoreSwitchedScene が入れ直す）。
        auto formulas = doc.formulas;
        auto prefabs = doc.prefabs;
        auto nodebeams = doc.nodebeams;
        std::size_t missing = 0;
        if (!loadKeepsLibraries_) {
            libBaseline_.clear();
            resolveLibraryAssets(formulas, prefabs, missing);
            resolveNodeBeamAssets(nodebeams, missing);
        }
        loadCaveat_ += unreadableFilesCaveat("グローバルの計算式 / プレハブ / ノード＆ビーム", missing);
        editor_.setFormulaAssets(std::move(formulas));
        editor_.setPrefabAssets(std::move(prefabs));
        editor_.setNodeBeamAssets(std::move(nodebeams));
    }
    editor_.setControllers(doc.controllers);
    editor_.setParams(doc.params);
    editor_.setCharts(doc.charts);
    editor_.setTables(doc.tables);
    editor_.setTransmissions(doc.transmissions);
    editor_.setJumps(doc.jumps);
    editor_.setPrefabEditObject(-1);
    editor_.setNodeBeamEditObject(-1);
    for (const auto& bIn : doc.bodies) createObject(ed::clampBody(bIn));
    editor_.bumpVehicleVersion();  // 走っている車両モデルは作り直す

    std::vector<ed::JointDesc> joints;
    for (const auto& jIn : doc.joints) {
        ed::JointDesc j = jIn;
        // 文書の中では 0 起点。実際の番号は既存ぶんだけずれる。
        if (j.bodyA >= 0) j.bodyA += int(base);
        if (j.bodyB >= 0) j.bodyB += int(base);
        joints.push_back(j);
    }
    editor_.setJoints(std::move(joints));
    {
        std::vector<ed::CableDesc> cables;
        for (const auto& cIn : doc.cables) {
            ed::CableDesc c = cIn;
            if (c.bodyA >= 0) c.bodyA += int(base);
            if (c.bodyB >= 0) c.bodyB += int(base);
            cables.push_back(c);
        }
        editor_.setCables(std::move(cables));
    }
    {
        std::vector<ed::EmitterDesc> emitters;
        for (const auto& mIn : doc.emitters) {
            ed::EmitterDesc m = mIn;
            if (m.body >= 0) m.body += int(base);
            emitters.push_back(m);
        }
        editor_.setEmitters(std::move(emitters));
    }
    {
        std::vector<ed::ClothDesc> cloths;
        for (const auto& cIn : doc.cloths) {
            ed::ClothDesc c = cIn;
            if (c.body >= 0) c.body += int(base);
            cloths.push_back(c);
        }
        editor_.setCloths(std::move(cloths));
    }
    {
        std::vector<ed::AudioSourceDesc> sources;
        for (auto a : doc.audioSources) {
            if (a.body >= 0) a.body += int(base);
            sources.push_back(a);
        }
        editor_.setAudioSources(std::move(sources));
        ed::AudioListenerDesc l = doc.audioListener;
        if (l.body >= 0) l.body += int(base);
        editor_.setAudioListener(doc.hasAudioListener, l);
    }
    // 水面と流体粒子（節が無い文書は無し）。系の種類は末尾の syncBackend が見る。
    editor_.setWater(doc.hasWater, doc.hasWater ? doc.water : ed::WaterDesc{});
    editor_.setFluid(doc.hasFluid, doc.hasFluid ? doc.fluid : ed::FluidDesc{});
    editor_.setShafts(doc.shafts);  // シャフト網（v35）。無い文書は空

    // イベントアセット。中身のノードの対象番号は、ジョイントと同じく今回
    // 足されたぶんの先頭（base / lightBase）だけずらす（カメラはスロット
    // 番号なのでそのまま）。付け先はオブジェクト側が BodyDesc::events
    // （createObject が desc ごと持ち込み済み）、ワールド側がこの一覧。
    // イベントの節を持たない文書は既定の構成へ - ライトを 1 灯も書かない
    // 文書が初期構成で開くのと同じ扱いで、「掴んでも動かないシーン」で
    // 始めさせないため。
    // 読めなかった共通イベントの件数（注意は下で共用 UI と並べて足す）。
    std::size_t sharedMissing = 0;
    // UI（Canvas・共用 UI・フォント）。節の無い文書は UI 無し。イベントより先に入れる:
    // Canvas を番号で指すノードは、入った先頭の番号（canvasBase）だけずらす。
    std::size_t canvasBase = 0;
    const std::string uiCaveat =
        loadUiFromDocument(ui_, doc, wizengine::UiState::LoadMode::Replace, libBaseline_,
                           canvasBase, !loadKeepsLibraries_);
    if (doc.hasEvents) {
        std::vector<ed::EventAssetDesc> assets;
        for (const auto& assetDoc : doc.eventAssets) {
            // 共通化したイベント（file あり）は中身をイベントライブラリから入れる。
            // 読めなくても参照は残す（中身は空 = 何もしない。ファイルを戻して
            // 読み直せば元に戻る。保存しても空で上書きはしない - 変更の目印が
            // 立たないため）。
            ed::EventAssetDesc assetIn = assetDoc;
            if (!assetIn.file.empty() && !loadKeepsLibraries_) {
                std::string reason;
                if (!readSharedEvent(assetIn, reason)) {
                    LOGW("scene", "shared event '%s': %s - it does nothing until the file "
                                  "is back", assetIn.name.c_str(), reason.c_str());
                    ++sharedMissing;
                }
            }
            ed::EventAssetDesc asset;
            asset.name = assetIn.name;
            asset.file = assetIn.file;
            for (const auto& nIn : assetIn.nodes) {
                ed::NodeDesc n = ed::clampNode(nIn);
                const ed::NodeTargetKind tk = ed::nodeTargetKind(n.kind);
                if (tk == ed::NodeTargetKind::Object && n.target >= 0) {
                    n.target += int(base);
                }
                if (tk == ed::NodeTargetKind::Light && n.target >= 0) {
                    n.target += int(lightBase);
                }
                if (tk == ed::NodeTargetKind::Canvas && n.target >= 0) {
                    n.target += int(canvasBase);
                }
                if (ed::nodeOtherIsObject(n.kind) && n.other >= 0) {
                    n.other += int(base);
                }
                asset.nodes.push_back(n);
            }
            asset.wires = assetIn.wires;
            assets.push_back(std::move(asset));
        }
        editor_.setEventAssets(std::move(assets), doc.worldEvents);
        resetGraphRuntime();
    } else {
        resetEventsToDefaults();
    }

    // テレイン。節の無い文書はテレイン無し（前のシーンのテレインは消す）。
    // 最後に syncBackend を呼ぶので、他の中身（オブジェクト・ジョイント・
    // ケーブル・設定）を全部入れたここで呼ぶ - 途中の状態で系の種類を判定して
    // 二度作り直さないため。XML の適用（keepSameTerrain）で同じテレインなら
    // 格子も当たり判定も作り直さない。
    setTerrainFromDocument(doc, keepSameTerrain);

    // 読込の注意（ステータスの末尾に足す日本語）。並びは計算式 / プレハブ（上の
    // resolveLibraryAssets の後で足した）→ テレイン（setTerrainFromDocument が
    // 足した）→ 共通イベント → 共用 UI の順。
    loadCaveat_ += unreadableFilesCaveat("共通イベント", sharedMissing);
    loadCaveat_ += uiCaveat;

    // 文書が Core 専用の機能を使っていれば系を切り替える（使わなくなって
    // いれば既定へ戻す）。setTerrainFromDocument の中で済んでいるので、ここは確認だけ。
    // シミュレート中ならジョイントとケーブルも張り直す。
    syncBackend();
    if (editor_.mode() == ed::AppMode::Simulate) {
        // シミュレート中に読んだ（Window モードの起動）ときも、開始・Reset と同じく
        // 文書の初速を与える。作ったばかりのボディは設計の姿勢にあるので、置き直しは
        // 姿勢を変えず、初速だけが効く（これが無いと起動直後は初速が 0 のまま
        // 始まり、Reset した後だけ効いていた）。
        restoreAuthoredPoses();
        buildJoints();
        buildCables();
        // 流体粒子: 前のシーンのぶんは compactObjects の系の作り直しで消えている。
        // syncBackend が作り直したならそこで足してあるので、無いときだけ足す。
        if (!physics_.hasFluid()) buildFluid();
    }
    snapshot();
}

// 文書の中身を今のシーンへ足す（取込用）。読込（loadDocument）と違って
// 何も消さない: メッシュ・プレハブは名前が重ならないものだけ足し、ボディは
// 後ろに追加、ジョイント・ケーブルの参照は追加ぶんの先頭番号だけずらす。
// 設定（option / visual / ground / terrain / ライト / カメラ / イベント）は
// 文書にあっても無視する（取り込む物の「構造」だけが欲しいので）。
std::string Scene::appendDocument(const ed::SceneDocument& doc) {
    {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        for (const auto& m : doc.meshes) {
            bool dup = false;
            for (const auto& have : meshes_) dup = dup || have.desc.name == m.name;
            if (dup) continue;
            MeshAsset a;
            a.desc = m;
            meshes_.push_back(std::move(a));
        }
    }
    // 足す側の文書がグローバルの計算式・プレハブを参照していれば中身を入れる。同じ名前が
    // 既にあれば今のものを残す（計算式と制御器はどちらも名前で付く）。重なる物は読む前に
    // 外す: 読みに行くと、今のシーンの同じ名前の変更の目印を上書き・消してしまう（保存で
    // 書かれない・ローカルにできなくなる）。
    auto prefabs = editor_.prefabAssets();
    auto formulas = editor_.formulaAssets();
    auto docPrefabs = newNamesOnly(doc.prefabs, prefabs, false);
    auto docFormulas = newNamesOnly(doc.formulas, formulas, true);
    {
        std::size_t missing = 0;
        resolveLibraryAssets(docFormulas, docPrefabs, missing);
    }
    prefabs.insert(prefabs.end(), docPrefabs.begin(), docPrefabs.end());
    editor_.setPrefabAssets(std::move(prefabs));
    {
        auto nodebeams = editor_.nodeBeamAssets();
        auto docNodeBeams = newNamesOnly(doc.nodebeams, nodebeams, false);
        if (!docNodeBeams.empty()) {
            std::size_t missing = 0;
            resolveNodeBeamAssets(docNodeBeams, missing);
            nodebeams.insert(nodebeams.end(), docNodeBeams.begin(), docNodeBeams.end());
            editor_.setNodeBeamAssets(std::move(nodebeams));
        }
    }
    if (!docFormulas.empty()) {
        formulas.insert(formulas.end(), docFormulas.begin(), docFormulas.end());
        editor_.setFormulaAssets(std::move(formulas));
    }
    {
        auto ctl = editor_.controllers();
        for (const auto& c : doc.controllers) {
            bool dup = false;
            for (const auto& have : ctl) dup = dup || have.formula == c.formula;
            if (!dup) ctl.push_back(c);
        }
        editor_.setControllers(std::move(ctl));
        // パラメータも足す（同名は今のシーンの値を残す）。
        auto params = editor_.params();
        for (const auto& p : doc.params) {
            bool dup = false;
            for (const auto& have : params) dup = dup || have.name == p.name;
            if (!dup) params.push_back(p);
        }
        editor_.setParams(std::move(params));
        auto charts = editor_.charts();
        charts.insert(charts.end(), doc.charts.begin(), doc.charts.end());
        editor_.setCharts(std::move(charts));
        // 表も足す（同名は今のシーンのものを残す。無ければ版を進めない）。
        if (!doc.tables.empty()) {
            auto tables = editor_.tables();
            for (const auto& t : doc.tables) {
                bool dup = false;
                for (const auto& have : tables) dup = dup || have.name == t.name;
                if (!dup) tables.push_back(t);
            }
            editor_.setTables(std::move(tables));
        }
        // AT も足す（同名は今のシーンのものを残す）。
        auto trans = editor_.transmissions();
        bool addedTrans = false;
        for (const auto& t : doc.transmissions) {
            bool dup = false;
            for (const auto& have : trans) dup = dup || have.name == t.name;
            if (!dup) {
                trans.push_back(t);
                addedTrans = true;
            }
        }
        if (addedTrans) editor_.setTransmissions(std::move(trans));
    }
    const std::size_t base = boxes_.size();
    for (const auto& bIn : doc.bodies) createObject(ed::clampBody(bIn));
    editor_.bumpVehicleVersion();
    {
        auto joints = editor_.joints();
        for (const auto& jIn : doc.joints) {
            ed::JointDesc j = jIn;
            if (j.bodyA >= 0) j.bodyA += int(base);
            if (j.bodyB >= 0) j.bodyB += int(base);
            joints.push_back(j);
        }
        editor_.setJoints(std::move(joints));
    }
    {
        auto cables = editor_.cables();
        for (const auto& cIn : doc.cables) {
            ed::CableDesc c = cIn;
            if (c.bodyA >= 0) c.bodyA += int(base);
            if (c.bodyB >= 0) c.bodyB += int(base);
            cables.push_back(c);
        }
        editor_.setCables(std::move(cables));
    }
    {
        auto emitters = editor_.emitters();
        for (const auto& mIn : doc.emitters) {
            ed::EmitterDesc m = mIn;
            if (m.body >= 0) m.body += int(base);
            emitters.push_back(m);
        }
        editor_.setEmitters(std::move(emitters));
    }
    {
        auto cloths = editor_.cloths();
        for (const auto& cIn : doc.cloths) {
            if (cloths.size() >= ed::kMaxCloths) break;
            ed::ClothDesc c = cIn;
            if (c.body >= 0) c.body += int(base);
            cloths.push_back(c);
        }
        editor_.setCloths(std::move(cloths));
    }
    {
        // 足す文書の音源は後ろへ。耳は足す文書が持っていればそれに置き換える。
        auto sources = editor_.audioSources();
        for (auto a : doc.audioSources) {
            if (a.body >= 0) a.body += int(base);
            sources.push_back(a);
        }
        editor_.setAudioSources(std::move(sources));
        if (doc.hasAudioListener) {
            ed::AudioListenerDesc l = doc.audioListener;
            if (l.body >= 0) l.body += int(base);
            editor_.setAudioListener(true, l);
        }
    }
    // 水面と流体粒子は単一要素: 足す文書が持っていればそれに置き換える
    // （持っていなければ今のまま）。
    if (doc.hasWater) editor_.setWater(true, doc.water);
    if (doc.hasFluid) editor_.setFluid(true, doc.fluid);
    if (!doc.shafts.empty()) editor_.setShafts(doc.shafts);  // シャフト網（v35）も同じ扱い
    // UI は後ろへ足す（共用 UI とフォントは名前が重ならないものだけ）。読めない
    // 共用 UI と名前の重なった物は loadUiFromDocument が LOGW に出し、件数を注意に返す。
    // 取込はイベントを入れないので、Canvas の先頭の番号は使わない。
    std::size_t canvasBase = 0;
    const std::string uiCaveat = loadUiFromDocument(
        ui_, doc, wizengine::UiState::LoadMode::Append, libBaseline_, canvasBase);
    editor_.bumpGraphVersion();
    syncBackend();
    if (editor_.mode() == ed::AppMode::Simulate) {
        buildJoints();
        buildCables();
    }
    snapshot();
    return uiCaveat;
}
