#include "app/RockyLink.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "autogen/HttpClient.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Versions.h"
#include "document/EditorTypes.h"
#include "scene/EditorState.h"
#include "scene/LinkedEdit.h"
#include "scene/Scene.h"

namespace wizengine {
namespace rockylink {
namespace {
// 口の版。読めなくなる変更をしたときだけ上げる（Rocky が起動時に照合する）。
constexpr int kApiVersion = 1;
// 適用を待つ長さ。始まってしまえば最後まで待つので、これは「順番待ち」の上限。
constexpr std::chrono::seconds kQueueWait{10};
// 1 回に入れ替えられる仮の箱の数。
constexpr std::size_t kMaxReplace = 64;

// 待っている間だけ、視聴者がいなくてもエンジンを動かす。
struct WaitScope {
    explicit WaitScope(EditorState& e) : editor(e) { editor.beginLinkedWait(); }
    ~WaitScope() { editor.endLinkedWait(); }
    WaitScope(const WaitScope&) = delete;
    WaitScope& operator=(const WaitScope&) = delete;
    EditorState& editor;
};

std::string failure(int code, const std::string& error, int& status) {
    status = code;
    nlohmann::json j;
    j["ok"] = false;
    j["error"] = error;
    return jsonDumpLenient(j);
}

// If-Match の値（"\"0123...\"" / 引用符なし）から版だけを取り出す。
std::string revisionOf(std::string tag) {
    if (tag.rfind("W/", 0) == 0) tag.erase(0, 2);
    if (tag.size() >= 2 && tag.front() == '"' && tag.back() == '"') {
        tag = tag.substr(1, tag.size() - 2);
    }
    return tag;
}
}  // namespace

std::string linkJson(Scene& scene, bool editorPage) {
    const EditorState& ed = scene.editor();
    nlohmann::json j;
    j["app"] = "CharonCore";
    j["api"] = kApiVersion;
    j["version"] = engineVersion();
    j["sceneVersion"] = editor::kSceneDocVersion;
    j["scene"] = ed.sceneFile();
    j["mode"] = editor::modeName(scene.mode());
    j["editorPage"] = editorPage && scene.editorEnabled();
    j["assetEdit"] = ed.prefabEditObject() >= 0 || ed.nodeBeamEditObject() >= 0;
    // append の replace が使えるか（無い版の Core は replace を読まずに足してしまう）。
    j["replace"] = true;
    return jsonDumpLenient(j);
}

std::string rockyStatusJson(const std::string& url) {
    nlohmann::json j;
    j["url"] = url;
    j["online"] = false;
    if (url.empty()) return jsonDumpLenient(j);
    net::HttpOptions opt;
    opt.connectTimeoutSec = 1;
    opt.readTimeoutSec = 2;
    opt.maxResponseBytes = 64 * 1024;
    const auto r = net::request("GET", net::joinUrl(url, "/api/link"), {}, "", "", opt);
    if (!r.ok()) return jsonDumpLenient(j);
    const auto reply = nlohmann::json::parse(r.body, nullptr, false);
    // 別のプログラムが同じポートにいることがある。名乗りを確かめる。
    if (!reply.is_object() || editor::jsonString(reply, "app", "") != "CharonRocky") {
        return jsonDumpLenient(j);
    }
    j["online"] = true;
    j["version"] = editor::jsonString(reply, "version", "");
    return jsonDumpLenient(j);
}

std::string append(Scene& scene, bool editorPage, const std::string& ifMatch,
                   const std::vector<std::string>& replace, const std::string& xml, int& status) {
    if (!scene.editorEnabled() || !editorPage) {
        return failure(403, "配置はエディタカメラのページの口からだけできます", status);
    }
    // 版の無い頼みは受けない。独自のヘッダを必須にすることで、よそのサイトを開いた
    // ブラウザから勝手に送られる（単純なフォームの POST）のも防げる。
    const std::string base = revisionOf(ifMatch);
    if (base.empty()) return failure(428, "If-Match（/scene.xml の ETag）が必要です", status);
    if (xml.empty()) return failure(400, "XML が空です", status);
    if (xml.size() > editor::kMaxXmlEditBytes) {
        return failure(413, "XML が大きすぎます（1MB まで）", status);
    }

    auto edit = std::make_shared<LinkedEdit>();
    std::string error;
    std::vector<std::string> warnings;
    if (!editor::parseXml(xml, edit->doc, error, &warnings)) {
        return failure(400, "XML が読めません: " + error, status);
    }
    if (edit->doc.bodies.empty()) return failure(400, "足す物がありません", status);
    if (!replace.empty()) {
        if (replace.size() > kMaxReplace) return failure(400, "入れ替える箱が多すぎます", status);
        if (edit->doc.bodies.size() != 1 || edit->doc.bodies[0].shape != editor::ShapeKind::Model) {
            return failure(400, "箱と入れ替えられるのは、モデルの部品 1 個だけです", status);
        }
        for (const auto& name : replace) {
            if (name.empty()) return failure(400, "入れ替える箱の名前が空です", status);
            if (std::find(edit->replace.begin(), edit->replace.end(), name) == edit->replace.end()) {
                edit->replace.push_back(name);
            }
        }
    }
    for (const auto& w : warnings) LOGW("rocky", "append: %s", w.c_str());
    edit->baseRevision = base;
    auto future = edit->done.get_future();

    EditorState& state = scene.editor();
    const WaitScope wait(state);
    {
        EditorState::Op op;
        op.kind = "linked.append";
        op.camera = scene.editorCamera();
        op.linked = edit;
        state.push(std::move(op));
    }
    if (future.wait_for(kQueueWait) != std::future_status::ready &&
        edit->take(LinkedEdit::Cancelled)) {
        return failure(503, "Core が応答しないため、配置を取りやめました", status);
    }
    // 残りの持ち主を Op だけにする: 適用の途中で例外が出たら約束が破れて get が投げる。
    edit.reset();
    LinkedEdit::Result r;
    try {
        r = future.get();
    } catch (const std::exception& e) {
        LOGE("rocky", "append failed: %s", e.what());
        return failure(500, "配置の途中で失敗しました。Core の画面でシーンを確かめてください",
                       status);
    }
    status = r.status;
    nlohmann::json j;
    j["ok"] = r.status == 200;
    j["revision"] = r.revision;
    if (r.status != 200) {
        j["error"] = r.error;
    } else {
        j["added"] = r.added;
        j["warnings"] = warnings;
    }
    return jsonDumpLenient(j);
}

}  // namespace rockylink
}  // namespace wizengine
