#include "autogen/SceneGenerator.h"

#include <algorithm>
#include <optional>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>

#include "autogen/AiClients.h"
#include "autogen/GlbBounds.h"
#include "autogen/HttpClient.h"
#include "autogen/ImageEncode.h"
#include "autogen/SceneDigest.h"
#include "autogen/SceneLayout.h"
#include "core/Ascii.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Utf8.h"
#include "core/Xml.h"
#include "document/SceneDocument.h"

namespace wizengine {
namespace autogen {

namespace ed = wizengine::editor;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

// ---- 小物 --------------------------------------------------------------------

std::string joinPath(const std::string& root, const std::string& rel) {
    if (root.empty()) return rel;
    return (fs::path(root) / fs::path(rel)).generic_string();
}

bool cancelled(const GenHooks& h) { return h.cancel && h.cancel->load(); }

void stage(const GenHooks& h, const char* name, double p) {
    if (h.stage) h.stage(name, std::clamp(p, 0.0, 1.0));
}

void note(const GenHooks& h, const std::string& line) {
    if (h.note) h.note(line);
}

std::string fmt(double v, const char* f = "%.3g") {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

// ---- 指示文に載せる「実在するファイル」の一覧 ---------------------------------
// LLM はもっともらしいファイル名（"sky.hdr"・"textures/wood.png"）を作り上げる。
// 文書としては正しいので検査を通り、読込で初めて「見つからない」になる（環境光は
// 前のまま・モデルは球で描く）。指示文に実在するものだけを並べて、それを防ぐ。
// 見ないフォルダはアセットパネルのモデル一覧と同じ（web / scenes / events /
// formulas / prefabs / terrains / materials）。Charon Rocky が置いた部品
// （models/rocky_*）は、上限で切られないよう先に載せる。
AssetInventory scanAssetInventory(const AiConfig& cfg) {
    constexpr std::size_t kMaxFiles = 2000;  // 歩くファイル数の上限
    constexpr std::size_t kMaxModels = 40;   // 指示文に載せるモデルの上限
    constexpr std::size_t kMaxOthers = 20;   // HDR / テクスチャの上限
    AssetInventory inv;
    const fs::path root(cfg.assetRoot);
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return inv;

    const std::set<std::string> skipDirs = {"web",      "scenes",   "events",
                                            "formulas", "prefabs",  "terrains",
                                            "materials"};
    std::vector<std::string> models;
    std::size_t walked = 0;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (++walked > kMaxFiles) break;
        const fs::path rel = fs::relative(it->path(), root, ec);
        if (ec) break;
        if (it.depth() == 0 && it->is_directory(ec) &&
            skipDirs.count(rel.generic_string())) {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        const std::string relText = rel.generic_string();
        // 空白・引用符入りの名前は属性の中で壊れやすいので載せない。
        if (relText.find_first_of(" \"<>&") != std::string::npos) continue;
        const std::string ext = toLowerAscii(rel.extension().string());
        if (ext == ".hdr") {
            inv.hdrs.push_back(relText);
        } else if ((ext == ".png" || ext == ".jpg" || ext == ".jpeg") &&
                   relText.rfind("textures/", 0) == 0) {
            inv.textures.push_back(relText);
        } else if (ext == ".glb" || ext == ".gltf") {
            models.push_back(relText);
        }
    }
    auto trim = [](std::vector<std::string>& v, std::size_t n) {
        std::sort(v.begin(), v.end());
        if (v.size() > n) v.resize(n);
    };
    trim(inv.hdrs, kMaxOthers);
    trim(inv.textures, kMaxOthers);
    std::sort(models.begin(), models.end());
    std::stable_partition(models.begin(), models.end(), [](const std::string& m) {
        return m.rfind("models/rocky_", 0) == 0;
    });
    if (models.size() > kMaxModels) models.resize(kMaxModels);
    for (const auto& m : models) {
        // 外接箱が読めないモデルは倍率を決められないので載せない。
        const Bounds b = gltfBounds(joinPath(cfg.assetRoot, m));
        if (!b.valid) continue;
        InventoryModel im;
        im.file = m;
        for (int a = 0; a < 3; ++a) im.size[a] = b.size(a);
        inv.models.push_back(im);
    }
    return inv;
}

// LLM との往復をそのまま書き残す（<generatedDir>/last_chat.txt）。指示文が
// 実際にどう組まれ、LLM が何を返し、どの警告で直させたかを後から読むため
// （「なぜこのシーンになったか」の切り分けはまずこれを見る）。キーは入らない。
void saveChatTranscript(const AiConfig& cfg, const std::vector<ChatMessage>& messages,
                        const std::string& lastReply,
                        const std::vector<std::string>& problems) {
    const std::string path = joinPath(cfg.assetRoot, cfg.generatedDir + "/last_chat.txt");
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f << "# model: " << cfg.llmModel << "  url: " << cfg.llmUrl << "\n";
    auto write = [&](const std::string& role, const std::string& text) {
        f << "\n======== " << role << " (" << text.size() << " chars) ========\n" << text
          << "\n";
    };
    for (const auto& m : messages) {
        write(m.role, m.content);
        // 画像そのもの（base64）は書かない（巨大になる）。中身は last_shots/ に残る。
        if (!m.images.empty()) {
            f << "(+ " << m.images.size() << " images, saved in "
              << cfg.generatedDir << "/last_shots/)\n";
        }
    }
    write("assistant", lastReply);
    f << "\n======== engine check: " << problems.size() << " problem(s) ========\n";
    for (const auto& p : problems) f << "- " << p << "\n";
}

// 見直しに使った画像を <generatedDir>/last_shots/ に残す（last_chat.txt と同じく
// 「LLM が何を見て直したか」を後から確かめるため。毎回上書き）。
void saveShots(const AiConfig& cfg, const std::vector<std::vector<uint8_t>>& jpegs) {
    const fs::path dir = fs::path(joinPath(cfg.assetRoot, cfg.generatedDir + "/last_shots"));
    std::error_code ec;
    fs::create_directories(dir, ec);
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (e.path().extension() == ".jpg") fs::remove(e.path(), ec);
    }
    for (std::size_t i = 0; i < jpegs.size(); ++i) {
        std::ofstream f(dir / ("shot" + std::to_string(i + 1) + ".jpg"),
                        std::ios::binary | std::ios::trunc);
        if (f) f.write(reinterpret_cast<const char*>(jpegs[i].data()),
                       std::streamsize(jpegs[i].size()));
    }
}

// ---- 文書（DOM）の手入れ -----------------------------------------------------

// <mesh rocky="説明" height="m">（Charon Rocky で作る物の申告）か。前の書き方の
// generate= も同じに扱う（検査で直させても残ったとき、モデルの無い geom にしない）。
bool isRockyMesh(const xml::Element& e) {
    return e.name() == "mesh" && (e.has("rocky") || e.has("generate"));
}

// <worldbody> 直下の <body> の <geom type="mesh" mesh=name> 全部に f(body, geom) を当てる。
template <typename Fn>
void forEachMeshGeom(xml::Element& root, const std::string& name, Fn&& f) {
    for (auto& wb : root.children()) {
        if (wb.name() != "worldbody") continue;
        for (auto& body : wb.children()) {
            if (body.name() != "body") continue;
            for (auto& g : body.children()) {
                if (g.name() == "geom" && g.attr("type") == "mesh" &&
                    g.attr("mesh") == name) {
                    f(body, g);
                }
            }
        }
    }
}

xml::Element& assetElement(xml::Element& root) {
    for (auto& c : root.children()) {
        if (c.name() == "asset") return c;
    }
    // <asset> は先頭近くに置く（<option> / <visual> の後）。
    auto& kids = root.children();
    std::size_t at = 0;
    while (at < kids.size() && (kids[at].name() == "option" || kids[at].name() == "visual"))
        ++at;
    kids.insert(kids.begin() + std::ptrdiff_t(at), xml::Element("asset"));
    return kids[at];
}

// 追加モード: 新しい文書が宣言せずに参照している既存のメッシュを宣言に
// 足す（足さないと文書の検査が「宣言が無い」と警告し、LLM に直させる羽目に
// なる。appendDocument は同じ名前のメッシュを二重に足さない）。
void injectExistingMeshes(xml::Element& root, const std::vector<ed::MeshAssetDesc>& have) {
    std::set<std::string> declared, used;
    for (const auto& c : root.children()) {
        if (c.name() != "asset") continue;
        for (const auto& m : c.children())
            if (m.name() == "mesh") declared.insert(m.attr("name"));
    }
    for (const auto& wb : root.children()) {
        if (wb.name() != "worldbody") continue;
        for (const auto& body : wb.children()) {
            for (const auto& g : body.children()) {
                if (g.name() == "geom" && g.attr("type") == "mesh") used.insert(g.attr("mesh"));
            }
        }
    }
    for (const auto& m : have) {
        if (!used.count(m.name) || declared.count(m.name)) continue;
        xml::Element e("mesh");
        e.set("name", m.name);
        e.set("file", m.file);
        e.setNumber("scale", m.scale, 6);
        assetElement(root).append(std::move(e));
    }
}

// 検査（LLM に直させる材料）。Rocky で作る物の申告に仮のファイル名を入れた
// 写しを文書として読み、警告と自前の決まりを集める（英語 = LLM 向け）。
std::vector<std::string> validate(const xml::Element& root) {
    std::vector<std::string> problems;
    if (root.name() != "wizengine") {
        problems.push_back("the root element must be <wizengine>, not <" + root.name() + ">");
        return problems;
    }
    xml::Element copy = root;
    for (auto& c : copy.children()) {
        if (c.name() != "asset") continue;
        for (auto& m : c.children()) {
            if (!isRockyMesh(m)) continue;
            const std::string name = m.attr("name");
            if (m.has("generate")) {
                problems.push_back("mesh '" + name +
                                   "' uses generate=, but Charon Core does not create models; build "
                                   "the object from boxes and spheres, or declare rocky=\"...\" if "
                                   "its exact shape matters");
            } else if (m.attr("rocky").empty()) {
                problems.push_back("mesh '" + name + "' has an empty rocky= description");
            }
            m.erase("generate");
            m.erase("rocky");
            m.erase("height");
            m.set("file", "models/rocky_pending.glb");
        }
    }
    std::vector<std::string> warnings;
    (void)ed::fromXml(copy, &warnings);
    problems.insert(problems.end(), warnings.begin(), warnings.end());
    return problems;
}

// Rocky で作る物の申告を取り出し、宣言を消して、その geom を仮の箱にする
// （箱 = 頼んだ高さ × geom の半径。body の名前・位置・質量はそのまま）。
std::vector<RockyPart> takeRockyParts(xml::Element& root) {
    constexpr std::size_t kMaxDescription = 300;  // バイト（画面と履歴に載せる長さ）
    std::vector<RockyPart> out;
    std::vector<double> heights;
    for (auto& a : root.children()) {
        if (a.name() != "asset") continue;
        auto& kids = a.children();
        for (auto it = kids.begin(); it != kids.end();) {
            if (!isRockyMesh(*it)) {
                ++it;
                continue;
            }
            RockyPart p;
            p.name = it->attr("name");
            p.description = it->has("rocky") ? it->attr("rocky") : it->attr("generate");
            p.description.resize(utf8PrefixLength(p.description, kMaxDescription));
            const double h = it->number("height", 1.0);
            heights.push_back(h > 0.0005 && h <= 200.0 ? h : 1.0);
            out.push_back(std::move(p));
            it = kids.erase(it);
        }
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        RockyPart& p = out[i];
        const double height = heights[i];
        forEachMeshGeom(root, p.name, [&](xml::Element& body, xml::Element& g) {
            const double radius = std::max(0.0005, g.number("size", height * 0.3));
            const double half[3] = {radius, height * 0.5, radius};
            g.set("type", "box");
            g.erase("mesh");
            g.erase("collision");
            g.erase("parts");
            g.setNumbers("size", half, 3, 6);
            if (!g.has("rgba")) g.set("rgba", "0.6 0.6 0.62 1");
            if (!body.attr("name").empty()) p.bodies.push_back(body.attr("name"));
        });
    }
    return out;
}

MeshExtent extentOf(const Bounds& b, double scale) {
    MeshExtent e;
    for (int a = 0; a < 3; ++a) e.half[a] = std::max(1e-3, b.size(a) * 0.5 * scale);
    return e;
}

}  // namespace

// 文書の <camera> を名前 camK でスロット K へ並べ直す（文書の並び順 = スロット番号）。
//   * 名前が camK の物はスロット K（K は 0..15。同じ K が 2 つなら先の物）
//   * 名前が無い / 読めない物は空いたスロットへ順に入れる。エディタカメラの
//     スロットが空いていれば最初の 1 つをそこへ（「視点を 1 つ書いた」= 見せたい絵）
//   * それでも空いたスロット（エディタカメラより前）は今のシーンのカメラ
//     （fallback）で埋める。無ければ既定の姿勢で active = false
// カメラを 1 つも書いていない文書は触らない（読込側が今のカメラを残す）。
static void arrangeCameras(const xml::Element& root, ed::SceneDocument& doc, int editorCam,
                    const std::vector<ed::CameraPose>& fallback) {
    if (!doc.hasCameras || doc.cameras.empty()) return;
    constexpr int kMaxSlots = 16;
    const int ec = std::clamp(editorCam, 0, kMaxSlots - 1);
    std::vector<std::string> names;
    for (const auto& c : root.children()) {
        if (c.name() != "worldbody") continue;
        for (const xml::Element* cam : c.all("camera")) names.push_back(cam->attr("name"));
        break;
    }
    names.resize(doc.cameras.size());
    std::vector<std::optional<ed::CameraPose>> slots(static_cast<std::size_t>(kMaxSlots));
    std::vector<ed::CameraPose> loose;
    for (std::size_t i = 0; i < doc.cameras.size(); ++i) {
        const std::string& n = names[i];
        int k = -1;
        if (n.size() > 3 && n.compare(0, 3, "cam") == 0 &&
            n.find_first_not_of("0123456789", 3) == std::string::npos && n.size() <= 5) {
            k = std::stoi(n.substr(3));
        }
        if (k >= 0 && k < kMaxSlots && !slots[std::size_t(k)]) {
            slots[std::size_t(k)] = doc.cameras[i];
        } else {
            loose.push_back(doc.cameras[i]);
        }
    }
    std::size_t li = 0;
    if (!slots[std::size_t(ec)] && li < loose.size()) slots[std::size_t(ec)] = loose[li++];
    for (int k = 0; k < kMaxSlots && li < loose.size(); ++k) {
        if (!slots[std::size_t(k)]) slots[std::size_t(k)] = loose[li++];
    }
    int last = ec;
    for (int k = 0; k < kMaxSlots; ++k) {
        if (slots[std::size_t(k)]) last = std::max(last, k);
    }
    std::vector<ed::CameraPose> out;
    for (int k = 0; k <= last; ++k) {
        if (slots[std::size_t(k)]) {
            out.push_back(*slots[std::size_t(k)]);
        } else if (std::size_t(k) < fallback.size()) {
            out.push_back(fallback[std::size_t(k)]);
        } else {
            ed::CameraPose p;
            p.active = false;
            out.push_back(p);
        }
    }
    out[std::size_t(ec)].active = true;  // エディタカメラは常に居る
    doc.cameras = std::move(out);
}

GenOutcome generateScene(const AiConfig& cfg, const GenRequest& req, const GenHooks& hooks) {
    GenOutcome out;
    out.mode = req.mode;
    auto fail = [&](std::string why) {
        out.ok = false;
        out.error = std::move(why);
        return out;
    };

    if (!cfg.llmConfigured()) {
        return fail("LLM が設定されていません（config.json の ai.llm.model と ai.llm.url）");
    }
    if (req.prompt.empty()) return fail("依頼文が空です");
    if (req.mode != GenMode::New && req.currentXml.size() > cfg.llmMaxSceneBytes) {
        return fail("今のシーンが大きすぎて LLM に渡せません（" +
                    std::to_string(req.currentXml.size() / 1024) + " KB > " +
                    std::to_string(cfg.llmMaxSceneBytes / 1024) +
                    " KB）。「新規」で作ってください");
    }

    // 今のシーン（編集 / 追加のとき）。
    ed::SceneDocument current;
    if (req.mode != GenMode::New) {
        std::string err;
        if (!ed::parseXml(req.currentXml, current, err)) {
            return fail("今のシーンの XML が読めません: " + err);
        }
    }

    PromptOptions po;
    po.assets = scanAssetInventory(cfg);
    po.editorCamera = req.editorCamera;
    LOGI("ai", "prompt inventory: %zu hdr, %zu textures, %zu models",
         po.assets.hdrs.size(), po.assets.textures.size(), po.assets.models.size());

    // 今のシーンの要約（編集 / 追加 / 見直し）。XML だけでは「左の赤い箱」
    // 「これ」がどれかを LLM が推理しきれないので、エンジンが計算して添える。
    std::string digest;
    if (req.mode != GenMode::New) {
        DigestOptions dopt;
        dopt.editorCamera = req.editorCamera;
        dopt.focus = req.focus;
        dopt.mentioned = resolveMentions(req.prompt, mentionableNames(current)).found;
        digest = describeScene(current, dopt);
        LOGI("ai", "scene summary: %zu bytes, %zu selected, %zu mentioned", digest.size(),
             dopt.focus.size(), dopt.mentioned.size());
    }

    const bool review = !req.reviewImages.empty();
    std::vector<ChatMessage> messages;
    messages.push_back({"system", buildSystemPrompt(po)});
    if (review) {
        ChatMessage m{"user",
                      buildReviewPrompt(req.prompt, req.currentXml, req.reviewViews, digest,
                                        req.placeholders)};
        m.images = req.reviewImages;
        messages.push_back(std::move(m));
    } else {
        messages.push_back(
            {"user", buildUserPrompt(req.mode, req.prompt, req.currentXml, digest, req.history)});
    }

    // ---- 1. LLM（壊れていれば直させる）----------------------------------
    xml::Element root;
    std::vector<std::string> lastProblems;
    bool accepted = false;
    long long tokensIn = 0, tokensOut = 0;
    for (int attempt = 0; attempt <= cfg.llmRepairs && !accepted; ++attempt) {
        if (cancelled(hooks)) return fail("キャンセルしました");
        stage(hooks, "llm", 0.1 + 0.25 * attempt);
        note(hooks, attempt == 0 ? "LLM に問い合わせています（" + cfg.llmModel + "）..."
                                 : "LLM に修正を依頼しています（" +
                                       std::to_string(attempt) + " 回目）...");
        LOGI("ai", "chat/completions model=%s attempt=%d", cfg.llmModel.c_str(), attempt + 1);
        const auto t0 = Clock::now();
        const ChatResult res = chatComplete(cfg, messages);
        if (cancelled(hooks)) return fail("キャンセルしました");
        if (!res.ok) {
            LOGW("ai", "chat/completions failed: %s", res.error.c_str());
            return fail("LLM の呼び出しに失敗しました: " + res.error);
        }
        tokensIn += res.promptTokens;
        tokensOut += res.completionTokens;
        const double secs =
            std::chrono::duration<double>(Clock::now() - t0).count();
        LOGI("ai", "reply %zu chars in %.1f s (tokens in %lld / out %lld)",
             res.content.size(), secs, res.promptTokens, res.completionTokens);
        note(hooks, "LLM の応答: " + std::to_string(res.content.size()) + " 文字 / " +
                        fmt(secs, "%.1f") + " 秒");

        // 見直しの 1 回目で「直す所なし」。
        if (review && attempt == 0 && replySaysNoChanges(res.content)) {
            saveChatTranscript(cfg, messages, res.content, {});
            out.ok = true;
            out.unchanged = true;
            return out;
        }

        std::string xmlText, err;
        lastProblems.clear();
        if (!extractSceneXml(res.content, xmlText, err)) {
            lastProblems.push_back(err);
        } else if (!xml::parse(xmlText, root, err)) {
            lastProblems.push_back("XML syntax error: " + err);
        } else {
            if (req.mode == GenMode::Append) injectExistingMeshes(root, current.meshes);
            lastProblems = validate(root);
            if (lastProblems.empty()) accepted = true;
        }
        for (const auto& p : lastProblems) LOGW("ai", "reply problem: %s", p.c_str());
        saveChatTranscript(cfg, messages, res.content, lastProblems);
        if (accepted) break;
        if (attempt == cfg.llmRepairs) {
            // 直しきれなかった。XML として読めていれば警告付きで使う
            // （文書層は既定値で補って必ず開ける）。読めなければ失敗。
            if (root.name() == "wizengine" && !xmlText.empty() &&
                xml::parse(xmlText, root, err)) {
                if (req.mode == GenMode::Append) injectExistingMeshes(root, current.meshes);
                note(hooks, "警告が残ったまま使います（" +
                                std::to_string(lastProblems.size()) + " 件）");
                out.warnings += int(lastProblems.size());
                accepted = true;
                break;
            }
            return fail("LLM が読める XML を返しませんでした: " +
                        (lastProblems.empty() ? std::string("?") : lastProblems.front()));
        }
        messages.push_back({"assistant", res.content});
        messages.push_back(
            {"user", repairPrompt("Your document has these problems:", lastProblems)});
        note(hooks, "応答に問題があります（" + std::to_string(lastProblems.size()) +
                        " 件）。直させます");
    }
    LOGI("ai", "LLM total tokens in %lld / out %lld", tokensIn, tokensOut);

    // ---- 2. Charon Rocky で作る物 -----------------------------------------
    // モデルはここでは作らない。仮の箱を置いて一覧を返し、ブラウザが Rocky へ促す。
    out.rockyParts = takeRockyParts(root);
    for (const auto& p : out.rockyParts) {
        LOGI("ai", "mesh '%s': box placeholder, to be designed in Charon Rocky", p.name.c_str());
        note(hooks, "「" + p.name + "」は仮の箱で置きます。形は Charon Rocky で作ってください（" +
                        p.description + "）");
    }

    // ---- 3. 文書に直して配置の後始末 -------------------------------------
    stage(hooks, "layout", 0.5);
    std::vector<std::string> warnings;
    ed::SceneDocument doc = ed::fromXml(root, &warnings);
    for (const auto& w : warnings) LOGW("ai", "document: %s", w.c_str());
    // カメラは並び順がスロット番号なので、名前 camN でスロットへ並べ直す（LLM は
    // エディタカメラを camN と書く。cam0 だけ書いても N 番の視点にならない）。
    if (req.mode != GenMode::Append) {
        arrangeCameras(root, doc, req.editorCamera,
                       req.mode == GenMode::Edit ? current.cameras : req.currentCameras);
    }

    // モデルは、ファイルが読めれば大きさを測る（重なりの後始末に使う）。
    MeshExtents extents;
    auto measure = [&](const std::vector<ed::MeshAssetDesc>& list) {
        for (const auto& m : list) {
            if (extents.count(m.name) || m.file.empty()) continue;
            const Bounds b = gltfBounds(joinPath(cfg.assetRoot, m.file));
            if (b.valid) extents[m.name] = extentOf(b, m.scale);
        }
    };
    measure(doc.meshes);
    measure(current.meshes);

    std::vector<bool> movable(doc.bodies.size(), true);
    std::vector<ed::BodyDesc> obstacles;
    if (req.mode == GenMode::Append) {
        obstacles = current.bodies;
    } else if (req.mode == GenMode::Edit) {
        // 編集モードは「動かした / 新しい物」だけを直す（触っていない物は
        // ユーザーが置いた場所のまま）。
        for (std::size_t i = 0; i < doc.bodies.size(); ++i) {
            const auto& b = doc.bodies[i];
            for (const auto& c : current.bodies) {
                if (c.name != b.name) continue;
                const bool same =
                    std::fabs(c.position.x - b.position.x) < 1e-3 &&
                    std::fabs(c.position.y - b.position.y) < 1e-3 &&
                    std::fabs(c.position.z - b.position.z) < 1e-3 &&
                    std::fabs(c.size.x - b.size.x) < 1e-3 &&
                    std::fabs(c.size.y - b.size.y) < 1e-3 &&
                    std::fabs(c.size.z - b.size.z) < 1e-3 && c.mesh == b.mesh;
                if (same) movable[i] = false;
                break;
            }
        }
    }
    if (req.mode == GenMode::Append) {
        // 追加モードの床と設定は今のシーンのもの（appendDocument は文書の
        // 設定を使わない）。
        doc.ground = current.ground;
        doc.hasTerrain = current.hasTerrain;
    }
    const LayoutReport lay = resolveOverlaps(doc, movable, obstacles, extents);
    for (const auto& n : lay.notes) LOGI("ai", "layout: %s", n.c_str());
    if (lay.lifted + lay.raisedToFloor > 0) {
        note(hooks, "重なっていた " + std::to_string(lay.lifted + lay.raisedToFloor) +
                        " 個を上へ載せ直しました");
    }

    out.xml = ed::toXmlText(doc);
    out.bodies = int(doc.bodies.size());
    out.warnings += int(warnings.size());
    out.ok = true;
    stage(hooks, "layout", 1.0);
    return out;
}

// ---- 実行係 ------------------------------------------------------------------

struct SceneGenerator::Shared {
    mutable std::mutex m;
    bool alive = true;   // false = shutdown 済み（apply を呼ばない）
    bool busy = false;
    std::atomic<bool> cancel{false};
    std::string stage;
    double progress = 0.0;
    std::deque<std::string> log;
    int seq = 0;         // ログが増えるたびに進む（ブラウザの描き直しの目印）
    bool lastOk = false;
    std::string lastMessage;
    std::string mode;
    bool reviewing = false;  // 見た目の見直しの往復の最中（段を "review" に寄せる）

    void addLog(const std::string& line) {
        std::lock_guard<std::mutex> lk(m);
        log.push_back(line);
        while (log.size() > 60) log.pop_front();
        ++seq;
    }
    // ワーカーが例外で抜けたときの後始末: busy を下ろして「失敗」で終える。
    void failWorker(const char* what) {
        std::lock_guard<std::mutex> lk(m);
        reviewing = false;
        lastOk = false;
        lastMessage = std::string("内部エラー: ") + what;
        log.push_back(lastMessage);
        ++seq;
        busy = false;
        stage = "failed";
    }
};

SceneGenerator::SceneGenerator(AiConfig cfg)
    : cfg_(std::move(cfg)), st_(std::make_shared<Shared>()) {}

SceneGenerator::~SceneGenerator() { shutdown(); }

void SceneGenerator::shutdown() {
    std::lock_guard<std::mutex> lk(st_->m);
    st_->alive = false;
    st_->cancel.store(true);
}

void SceneGenerator::cancel() {
    std::lock_guard<std::mutex> lk(st_->m);
    if (!st_->busy) return;
    st_->cancel.store(true);
    st_->stage = "cancelling";
    st_->log.push_back("キャンセルしています（進行中の通信が終わるまで待ちます）...");
    ++st_->seq;
}

bool SceneGenerator::start(GenRequest req, ApplyFn apply, std::string& whyNot,
                           SnapshotFn snapshot, DoneFn done) {
    {
        std::lock_guard<std::mutex> lk(st_->m);
        if (!st_->alive) {
            whyNot = "終了処理中です";
            return false;
        }
        if (st_->busy) {
            whyNot = "前の生成がまだ終わっていません";
            return false;
        }
        st_->busy = true;
        st_->cancel.store(false);
        st_->stage = "llm";
        st_->progress = 0.0;
        st_->log.clear();
        st_->log.push_back("開始: " + std::string(genModeName(req.mode)) + " - " +
                           // 字の途中で切らない（切れた UTF-8 は /scene の JSON を作れなくする）。
                           (req.prompt.size() > 120
                                ? req.prompt.substr(0, utf8PrefixLength(req.prompt, 120)) + "..."
                                : req.prompt));
        st_->mode = genModeName(req.mode);
        ++st_->seq;
    }
    LOGI("ai", "scene generation started (mode %s)", genModeName(req.mode));
    // 切り離したスレッドが共有状態を持つ（shared_ptr）。通信の途中で
    // SceneGenerator が消えても、状態はスレッドが終わるまで生きている。
    std::shared_ptr<Shared> st = st_;
    AiConfig cfg = cfg_;
    auto worker = [st, cfg, req = std::move(req), apply = std::move(apply),
                   snapshot = std::move(snapshot), done = std::move(done)]() {
        GenHooks hooks;
        hooks.cancel = &st->cancel;
        hooks.stage = [st](const std::string& s, double p) {
            std::lock_guard<std::mutex> lk(st->m);
            if (st->stage == "cancelling") return;
            // 見直しの往復の間は段の名前を "review" に寄せ、進みは 95〜100% の中で動かす
            // （LLM の段の初めへ戻って見えないように）。
            if (st->reviewing) {
                st->stage = "review";
                st->progress = std::max(st->progress, 0.95 + 0.05 * p);
                return;
            }
            st->stage = s;
            // 段ごとの区間を全体の進みへ（LLM 0〜95%、後始末 95〜100%）。
            if (s == "llm") st->progress = 0.95 * p;
            else st->progress = 0.95 + 0.05 * p;
        };
        hooks.note = [st](const std::string& line) { st->addLog(line); };

        auto run = [&](const GenRequest& r) {
            GenOutcome res;
            try {
                res = generateScene(cfg, r, hooks);
            } catch (const std::exception& e) {
                res.ok = false;
                res.error = std::string("内部エラー: ") + e.what();
                LOGE("ai", "scene generation threw: %s", e.what());
            }
            return res;
        };
        // 適用（ロックの中 = shutdown と入れ違わない）。適用できたら true。
        auto applyLocked = [&](const GenOutcome& res) {
            std::lock_guard<std::mutex> lk(st->m);
            if (!st->alive || !res.ok || st->cancel.load()) return false;
            return apply(res);
        };

        GenOutcome res = run(req);
        const bool applied = applyLocked(res);
        int revisions = 0;

        // ---- 見た目の見直し -------------------------------------------------
        // 適用したシーンを撮って、画像付きで LLM に見せる。失敗しても（画像を受けない
        // モデル・撮れない）適用済みのシーンはそのまま残す = 見直しは「おまけ」。
        for (int round = 0; applied && snapshot && round < cfg.visionRounds; ++round) {
            if (st->cancel.load()) break;
            {
                std::lock_guard<std::mutex> lk(st->m);
                st->reviewing = true;
                st->stage = "review";
            }
            hooks.note("見た目を確認しています（画面を撮影: " + std::to_string(round + 1) + " 回目）...");
            SnapshotSet set;
            std::string err;
            if (!snapshot(set, err) || set.shots.empty()) {
                hooks.note("撮影できなかったので見た目の確認を省きます（" + err + "）");
                LOGW("ai", "vision review skipped: %s", err.c_str());
                break;
            }
            GenRequest r2;
            r2.mode = GenMode::Edit;
            r2.prompt = req.prompt;
            for (const auto& p : res.rockyParts) {
                r2.placeholders.insert(r2.placeholders.end(), p.bodies.begin(), p.bodies.end());
            }
            r2.currentXml = set.sceneXml;
            r2.focus = req.focus;  // 要約の「選択中の物」も同じ物を指し続ける
            r2.editorCamera = req.editorCamera;
            r2.currentCameras = req.currentCameras;
            std::vector<std::vector<uint8_t>> jpegs;
            std::size_t bytes = 0;
            for (const auto& shot : set.shots) {
                auto jpg = encodeJpeg(shot.rgba.data(), shot.width, shot.height,
                                      cfg.visionQuality);
                if (jpg.empty()) continue;
                bytes += jpg.size();
                r2.reviewImages.push_back(jpegDataUrl(jpg));
                r2.reviewViews.push_back(shot.view);
                jpegs.push_back(std::move(jpg));
            }
            saveShots(cfg, jpegs);
            if (r2.reviewImages.empty()) {
                hooks.note("画像を作れなかったので見た目の確認を省きます");
                break;
            }
            LOGI("ai", "vision review %d: %zu images, %zu KB", round + 1,
                 r2.reviewImages.size(), bytes / 1024);
            hooks.note("画像 " + std::to_string(r2.reviewImages.size()) + " 枚（" +
                       std::to_string(bytes / 1024) + " KB）を LLM に見せています...");
            GenOutcome r = run(r2);
            if (!r.ok) {
                // 画像を受けないモデルはここで 400 になる。シーンは適用済みのまま。
                hooks.note("見た目の確認はできませんでした（" + r.error + "）");
                LOGW("ai", "vision review failed: %s", r.error.c_str());
                break;
            }
            if (r.unchanged) {
                hooks.note("見た目の確認: 直す所はありません");
                break;
            }
            if (!applyLocked(r)) break;
            ++revisions;
            res.bodies = r.bodies;
            // 前の往復の申告は残す（適用済みの文書では、もうただの箱になっている）。
            for (auto& p : r.rockyParts) {
                const bool known =
                    std::any_of(res.rockyParts.begin(), res.rockyParts.end(),
                                [&](const RockyPart& q) { return q.name == p.name; });
                if (!known) res.rockyParts.push_back(std::move(p));
            }
            res.warnings = r.warnings;
            hooks.note("見た目の確認で直したシーンを適用しました（" +
                       std::to_string(round + 1) + " 回目）");
        }

        // 終わりの知らせ（履歴の記録）。busy のうちに呼ぶ = 記録が済む前に次の
        // 生成が始まらない。終了処理の後は呼ばない（呼び手が Scene を触るため）。
        if (done) {
            bool alive = false;
            {
                std::lock_guard<std::mutex> lk(st->m);
                alive = st->alive;
            }
            if (alive) {
                try {
                    done(res, applied, revisions);
                } catch (const std::exception& e) {
                    LOGW("ai", "history: %s", e.what());
                }
            }
        }

        std::lock_guard<std::mutex> lk(st->m);
        st->reviewing = false;
        if (applied && st->alive) {
            st->lastOk = true;
            st->lastMessage = "AI シーンを適用しました（物体 " + std::to_string(res.bodies) +
                              (res.rockyParts.empty()
                                   ? ""
                                   : "、Rocky で作る物 " + std::to_string(res.rockyParts.size())) +
                              (res.warnings ? "、警告 " + std::to_string(res.warnings) : "") +
                              (revisions ? "、見た目で修正 " + std::to_string(revisions) + " 回"
                                         : "") +
                              "）";
        } else {
            st->lastOk = false;
            st->lastMessage = res.ok ? std::string("キャンセルしました") : res.error;
        }
        st->log.push_back(st->lastMessage);
        ++st->seq;
        st->busy = false;
        st->stage = st->lastOk ? "done" : "failed";
        st->progress = st->lastOk ? 1.0 : st->progress;
        if (st->alive) {
            LOGI("ai", "scene generation %s", st->lastOk ? "applied" : "ended without result");
        }
    };
    // 切り離したスレッドで未捕捉の例外はプロセスごと落とす（std::terminate）。本体が
    // 自分で受けていない所（適用・撮影・画像の符号化・ファイルへの記録・メモリ不足）で
    // 投げても、その依頼だけを失敗にして続ける。
    std::thread([st, worker = std::move(worker)]() {
        try {
            worker();
        } catch (const std::exception& e) {
            LOGE("ai", "scene generation worker threw: %s", e.what());
            st->failWorker(e.what());
        } catch (...) {
            LOGE("ai", "scene generation worker threw an unknown exception");
            st->failWorker("unknown exception");
        }
    }).detach();
    return true;
}

nlohmann::json SceneGenerator::statusJson() const {
    nlohmann::json j;
    const auto llm = net::parseUrl(cfg_.llmUrl);
    const bool https = net::httpsSupported();
    const bool llmOk = cfg_.llmConfigured() && llm.valid && (llm.scheme == "http" || https);
    // 使えないときの理由（ブラウザが言い分ける）。以前は理由を問わず「未設定」と
    // 出していたので、モデル名を書いても https 不可のビルドでは「model が未設定」に
    // 見えた。"model" = 空、"url" = 読めない URL、"https" = https の接続先なのに
    // OpenSSL 無しのビルド。
    auto issue = [&](bool configured, const net::Url& u) -> const char* {
        if (!configured) return "config";
        if (!u.valid) return "url";
        if (u.scheme != "http" && !https) return "https";
        return "";
    };
    j["llm"] = llmOk;
    j["llmIssue"] = cfg_.llmModel.empty() ? "model" : issue(cfg_.llmConfigured(), llm);
    j["llmModel"] = cfg_.llmModel;
    j["llmHost"] = llm.valid ? llm.host : std::string();
    j["https"] = https;
    std::lock_guard<std::mutex> lk(st_->m);
    j["busy"] = st_->busy;
    j["stage"] = st_->stage;
    j["progress"] = st_->progress;
    j["seq"] = st_->seq;
    j["log"] = nlohmann::json(std::vector<std::string>(st_->log.begin(), st_->log.end()));
    j["lastOk"] = st_->lastOk;
    j["message"] = st_->lastMessage;
    return j;
}

}  // namespace autogen
}  // namespace wizengine
