// アセットパネルのフォルダの操作（edit.asset.mkdir / move / rename）の Scene 側。
//   ・本当のファイルを動かすのは scene/AssetFolders（ここは手順と、開いているシーンの扱い）
//   ・移したら assets/ の中の参照（シーン・プレハブ・UI・.terrain など）を書き換え、
//     開いているシーンが動かしたパスを使っていれば、今の中身（保存していない編集も込み）の
//     参照を書き換えて読み直す（📄 XML の適用と同じ loadDocument）
//   ・読み直すと消えるもの（保存していないテレイン・グローバルの資産の編集）があるときは、
//     ファイルを動かす前に断る
// PHYSICS スレッド（Op の適用）。エディタモードだけ。

#include "scene/SceneInternal.h"

#include "scene/AssetFolders.h"
#include "scene/SharedAssetFile.h"
#include "scene/UiFiles.h"
#include "nodebeam/NodeBeamXml.h"

namespace af = wizengine::assetfolders;

namespace {

// ステータスに並べるファイルの一覧（多ければ先頭だけ + 件数）。
std::string fileList(const std::vector<std::string>& files) {
    std::string out;
    const std::size_t shown = std::min<std::size_t>(files.size(), 4);
    for (std::size_t i = 0; i < shown; ++i) out += (i ? "・" : "") + files[i];
    if (files.size() > shown) out += " ほか " + std::to_string(files.size() - shown) + " 個";
    return out;
}

std::vector<std::string> pathList(const nlohmann::json& j) {
    std::vector<std::string> out;
    if (!j.is_array()) return out;
    for (const auto& v : j) {
        if (v.is_string()) out.push_back(v.get<std::string>());
    }
    return out;
}

}  // namespace

bool Scene::libraryEditsPending() {
    const ed::SceneDocument doc = document();
    // 覚え（読んだ / 書いたときのテキスト）と今の中身が違えば、保存していない編集がある。
    auto differs = [&](const char* kind, const std::string& name, const std::string& text) {
        const std::string* known = libBaseline_.find(kind, name);
        return known && *known != text;
    };
    for (const auto& g : doc.formulas) {
        if (!g.file.empty() && differs("formula", g.name, ed::formulaToLibraryXmlText(g))) return true;
    }
    for (const auto& d : doc.prefabs) {
        if (!d.file.empty() && differs("prefab", d.name, ed::prefabToLibraryXmlText(d, doc.meshes))) {
            return true;
        }
    }
    for (const auto& d : doc.nodebeams) {
        if (!d.file.empty() &&
            differs("nodebeam", d.name, wizengine::nodebeam::nodeBeamToLibraryXmlText(d))) {
            return true;
        }
    }
    for (const auto& u : doc.uiAssets) {
        if (!u.file.empty() &&
            differs(wizengine::uifiles::kUiLibraryKind, u.name, wizengine::uifiles::libraryText(u))) {
            return true;
        }
    }
    for (const auto& e : editor_.eventAssets()) {
        if (!e.file.empty() && editor_.eventAssetDirty(e.name)) return true;
    }
    return false;
}

void Scene::applyAssetFolderOp(const std::string& kind, const nlohmann::json& a) {
    if (!editor_.isEditor()) {
        editor_.setStatus("フォルダの整理はエディタモードでだけできます");
        return;
    }
    if (kind == "asset.refresh") {
        // 開いている文書を再読込せず、一覧とフォルダの木だけを更新する。
        editor_.refreshSceneFiles();
        refreshTerrainFiles();
        editor_.refreshLibraries();
        editor_.setStatus("アセット一覧を更新しました");
        return;
    }
    if (kind == "asset.mkdir") {
        std::string created, error;
        if (!af::makeFolder(ed::jsonString(a, "parent", ""), ed::jsonString(a, "name", ""),
                            created, error)) {
            editor_.setStatus("フォルダを作れません: " + error);
            return;
        }
        editor_.bumpAssetTree();
        editor_.setStatus("フォルダ assets/" + created + " を作りました");
        return;
    }

    std::vector<af::Rename> renames;
    std::string error;
    if (kind == "asset.move") {
        if (!af::planMove(pathList(a.value("paths", nlohmann::json::array())),
                          ed::jsonString(a, "to", ""), renames, error)) {
            editor_.setStatus("移せません: " + error);
            return;
        }
    } else if (kind == "asset.rename") {
        if (!af::planRename(ed::jsonString(a, "path", ""), ed::jsonString(a, "name", ""), renames,
                            error)) {
            editor_.setStatus("名前を変えられません: " + error);
            return;
        }
    } else {
        return;
    }
    if (renames.empty()) return;  // 同じ場所 / 同じ名前

    // 開いているシーンが動かすパスを使っているか（今の中身 = 保存していない編集も込み）。
    const std::string current = documentXml();
    std::size_t changed = 0;
    const std::string rewritten = af::rewriteText(current, renames, changed);
    const bool reload = changed > 0;
    if (reload && terrainDirty()) {
        editor_.setStatus("移せません: このシーンはそのファイルを使っていて、テレインに保存していない"
                          "編集があります（💾 保存してから移してください）");
        return;
    }
    if (reload && libraryEditsPending()) {
        editor_.setStatus("移せません: このシーンはそのファイルを使っていて、グローバルの資産に"
                          "保存していない編集があります（💾 保存してから移してください）");
        return;
    }
    // 読み直す文書を先に確かめる（読めなければファイルを動かさない）。
    ed::SceneDocument doc;
    if (reload) {
        std::string parseError;
        std::vector<std::string> warnings;
        if (!ed::parseXml(rewritten, doc, parseError, &warnings)) {
            LOGW("assets", "move: the rewritten scene does not parse: %s", parseError.c_str());
            editor_.setStatus("移せません: 書き換えたシーンが読めません（" + parseError + "）");
            return;
        }
    }

    if (!af::applyRenames(renames, error)) {
        LOGW("assets", "move failed: %s", renames.front().from.c_str());
        editor_.setStatus("移せません: " + error);
        return;
    }
    std::vector<std::string> errors;
    const std::vector<std::string> written = af::rewriteReferences(renames, errors);
    for (const auto& e : errors) LOGW("assets", "reference rewrite failed: %s", e.c_str());
    for (const auto& r : renames) {
        LOGI("assets", "moved %s -> %s", r.from.c_str(), r.to.c_str());
    }
    if (reload) loadDocument(doc, false);  // 動かしたパスで読み直す（シーン名はそのまま）

    editor_.refreshLibraries();
    editor_.refreshSceneFiles();
    editor_.bumpAssetTree();

    std::string msg = renames.size() == 1
                          ? "assets/" + renames.front().from + " → assets/" + renames.front().to
                          : std::to_string(renames.size()) + " 個を assets/" +
                                ed::jsonString(a, "to", "") + " へ移しました";
    if (renames.size() == 1) msg += kind == "asset.rename" ? "（名前を変えました）" : "（移しました）";
    if (!written.empty()) {
        msg += "。参照を書き換えたファイル " + std::to_string(written.size()) + " 個: " +
               fileList(written);
    }
    if (reload) msg += "。開いているシーンも書き換えました";
    if (!errors.empty()) {
        msg += "。書き換えられなかったファイル " + std::to_string(errors.size()) +
               " 個（ログを見てください）";
    }
    editor_.setStatus(msg);
}
