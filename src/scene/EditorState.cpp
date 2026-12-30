#include "scene/EditorState.h"

#include "core/AssetFind.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "core/Ascii.h"
#include "core/AssetError.h"
#include "core/FileBytes.h"
#include "core/Log.h"
#include "core/SafeName.h"
#include "scene/SharedAssetFile.h"
#include "scene/UiFiles.h"
#include "splat/SplatCloud.h"

// 保存名に使ってよい文字だけ残す。".." や "/" を弾くのが目的（保存先は
// assets/scenes に固定したい）。
std::string EditorState::sanitizeSceneName(const std::string& name) {
    return wizengine::sanitizeSafeName(name);
}

void EditorState::push(Op op) {
    std::lock_guard<std::mutex> lk(mutex_);
    // 暴走したクライアントがキューを膨らませても、物理スレッドが 1 パスで
    // 捌ける量を大きく超えないように上限を置く。
    if (pending_.size() >= 512) return;
    pending_.push_back(std::move(op));
    pendingCount_.store(int(pending_.size()));
}

std::vector<EditorState::Op> EditorState::drain() {
    std::vector<Op> out;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        out.swap(pending_);
        pendingCount_.store(0);
    }
    return out;
}

std::vector<wizengine::editor::JointDesc> EditorState::joints() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return joints_;
}

void EditorState::setJoints(std::vector<wizengine::editor::JointDesc> joints) {
    std::lock_guard<std::mutex> lk(mutex_);
    joints_ = std::move(joints);
    ++jointsVersion_;
}

int EditorState::addJoint(const wizengine::editor::JointDesc& joint) {
    std::lock_guard<std::mutex> lk(mutex_);
    joints_.push_back(joint);
    ++jointsVersion_;
    return int(joints_.size()) - 1;
}

bool EditorState::removeJoint(int index) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (index < 0 || std::size_t(index) >= joints_.size()) return false;
    joints_.erase(joints_.begin() + index);
    ++jointsVersion_;
    return true;
}

void EditorState::jointsIfChanged(std::uint64_t& seen,
                                  std::vector<wizengine::editor::JointDesc>& out) const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (seen == jointsVersion_) return;
    out = joints_;
    seen = jointsVersion_;
}

std::size_t EditorState::jointCount() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return joints_.size();
}

std::vector<wizengine::editor::CableDesc> EditorState::cables() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return cables_;
}

void EditorState::setCables(std::vector<wizengine::editor::CableDesc> cables) {
    std::lock_guard<std::mutex> lk(mutex_);
    cables_ = std::move(cables);
    ++cablesVersion_;
}

int EditorState::addCable(const wizengine::editor::CableDesc& cable) {
    std::lock_guard<std::mutex> lk(mutex_);
    cables_.push_back(cable);
    ++cablesVersion_;
    return int(cables_.size()) - 1;
}

bool EditorState::removeCable(int index) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (index < 0 || std::size_t(index) >= cables_.size()) return false;
    cables_.erase(cables_.begin() + index);
    ++cablesVersion_;
    return true;
}

void EditorState::cablesIfChanged(std::uint64_t& seen,
                                  std::vector<wizengine::editor::CableDesc>& out) const {
    std::lock_guard<std::mutex> lk(mutex_);
    if (seen == cablesVersion_) return;
    out = cables_;
    seen = cablesVersion_;
}

std::size_t EditorState::cableCount() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return cables_.size();
}

std::vector<wizengine::editor::EmitterDesc> EditorState::emitters() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return emitters_;
}

void EditorState::setEmitters(std::vector<wizengine::editor::EmitterDesc> emitters) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        emitters_ = std::move(emitters);
    }
    emitterVersion_.fetch_add(1);
}

std::vector<wizengine::editor::ClothDesc> EditorState::cloths() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return cloths_;
}

void EditorState::setCloths(std::vector<wizengine::editor::ClothDesc> cloths) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        cloths_ = std::move(cloths);
    }
    clothVersion_.fetch_add(1);
}

// ---- オーディオ -------------------------------------------------------------------

std::vector<wizengine::editor::AudioSourceDesc> EditorState::audioSources() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return audioSources_;
}

std::size_t EditorState::audioSourceCount() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return audioSources_.size();
}

void EditorState::setAudioSources(std::vector<wizengine::editor::AudioSourceDesc> sources) {
    if (sources.size() > wizengine::editor::kMaxAudioSources) {
        sources.resize(wizengine::editor::kMaxAudioSources);
    }
    for (auto& a : sources) a = wizengine::editor::clampAudioSource(std::move(a));
    {
        std::lock_guard<std::mutex> lk(mutex_);
        audioSources_ = std::move(sources);
    }
    audioVersion_.fetch_add(1);
}

wizengine::editor::AudioListenerDesc EditorState::audioListener() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return audioListener_;
}

bool EditorState::hasAudioListener() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return hasAudioListener_;
}

void EditorState::setAudioListener(bool has,
                                   const wizengine::editor::AudioListenerDesc& listener) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        hasAudioListener_ = has;
        audioListener_ = wizengine::editor::clampAudioListener(listener);
    }
    audioVersion_.fetch_add(1);
}

// ---- 水面と流体粒子 -----------------------------------------------------------

wizengine::editor::ShaftsDesc EditorState::shafts() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return shafts_;
}

void EditorState::setShafts(const wizengine::editor::ShaftsDesc& shafts) {
    std::lock_guard<std::mutex> lk(mutex_);
    shafts_ = shafts;
}

wizengine::editor::WaterDesc EditorState::water() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return water_;
}

bool EditorState::hasWater() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return hasWater_;
}

void EditorState::setWater(bool has, const wizengine::editor::WaterDesc& water) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        hasWater_ = has;
        water_ = wizengine::editor::clampWater(water);
    }
    waterVersion_.fetch_add(1);
}

wizengine::editor::FluidDesc EditorState::fluid() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return fluid_;
}

bool EditorState::hasFluid() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return hasFluid_;
}

void EditorState::setFluid(bool has, const wizengine::editor::FluidDesc& fluid) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        hasFluid_ = has;
        fluid_ = wizengine::editor::clampFluid(fluid);
    }
    fluidVersion_.fetch_add(1);
}

// ---- イベントアセット -------------------------------------------------------
// 変更は必ず graphVersion_ を進める（物理スレッドが実行キャッシュを取り直す
// 合図）。mutex_ の下で書き、読みはコピーで返す - ジョイントと同じ流儀。
// ノードとワイヤーは「どのアセットのものか」を必ず伴う: 同じ id が別の
// アセットにも居るので、名前を落とすと黙って別のノードを触ってしまう。

namespace {
// name のアセットを探す（見つからなければ nullptr）。呼び出し側は mutex_ を
// 取っていること。
template <typename T>
T* findAsset(std::vector<T>& list, const std::string& name) {
    for (auto& a : list) {
        if (a.desc.name == name) return &a;
    }
    return nullptr;
}
}  // namespace

std::vector<wizengine::editor::EventAssetDesc> EditorState::eventAssets() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<wizengine::editor::EventAssetDesc> out;
    out.reserve(events_.size());
    for (const auto& a : events_) out.push_back(a.desc);
    return out;
}

bool EditorState::hasEventAsset(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& a : events_) {
        if (a.desc.name == name) return true;
    }
    return false;
}

void EditorState::setEventAssets(
    std::vector<wizengine::editor::EventAssetDesc> assets,
    std::vector<std::string> worldEvents) {
    std::lock_guard<std::mutex> lk(mutex_);
    events_.clear();
    for (auto& d : assets) {
        EventAssetState st;
        // id はアセット内で一意なら何でもよい（読み込んだ文書の番号をその
        // まま使う）。次の採番だけ最大値の先へ動かす。
        for (const auto& n : d.nodes) {
            if (n.id >= st.nextNodeId) st.nextNodeId = n.id + 1;
        }
        st.desc = std::move(d);
        events_.push_back(std::move(st));
    }
    worldEvents_ = std::move(worldEvents);
    fireCounts_.clear();
    graphVersion_.fetch_add(1);
}

bool EditorState::addEventAsset(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (name.empty() || findAsset(events_, name) != nullptr) return false;
    EventAssetState st;
    st.desc.name = name;
    events_.push_back(std::move(st));
    graphVersion_.fetch_add(1);
    return true;
}

bool EditorState::addEventAsset(wizengine::editor::EventAssetDesc desc) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (desc.name.empty() || findAsset(events_, desc.name) != nullptr) return false;
    EventAssetState st;
    for (const auto& n : desc.nodes) {
        if (n.id >= st.nextNodeId) st.nextNodeId = n.id + 1;
    }
    st.desc = std::move(desc);
    events_.push_back(std::move(st));
    graphVersion_.fetch_add(1);
    return true;
}

bool EditorState::setEventAssetFile(const std::string& name, const std::string& file) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* a = findAsset(events_, name);
    if (a == nullptr) return false;
    a->desc.file = file;
    a->dirty = false;
    return true;
}

bool EditorState::eventAssetDirty(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& a : events_) {
        if (a.desc.name == name) return a.dirty;
    }
    return false;
}

void EditorState::clearEventAssetDirty(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (EventAssetState* a = findAsset(events_, name)) a->dirty = false;
}

void EditorState::markEventAssetDirty(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (EventAssetState* a = findAsset(events_, name)) a->dirty = true;
}

bool EditorState::removeEventAsset(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = events_.size();
    events_.erase(std::remove_if(events_.begin(), events_.end(),
                                 [&name](const EventAssetState& a) {
                                     return a.desc.name == name;
                                 }),
                  events_.end());
    if (events_.size() == before) return false;
    // ワールドの付け先も外す（オブジェクト側は Scene が外す - BodyDesc を
    // 持っているのは向こうなので）。
    worldEvents_.erase(
        std::remove(worldEvents_.begin(), worldEvents_.end(), name),
        worldEvents_.end());
    graphVersion_.fetch_add(1);
    return true;
}

std::vector<std::string> EditorState::worldEvents() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return worldEvents_;
}

bool EditorState::attachWorldEvent(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (findAsset(events_, name) == nullptr) return false;  // 無いものは付けない
    if (std::find(worldEvents_.begin(), worldEvents_.end(), name) !=
        worldEvents_.end()) {
        return false;  // 二重付けは意味が無い（同じことを 2 回する）
    }
    worldEvents_.push_back(name);
    graphVersion_.fetch_add(1);
    return true;
}

bool EditorState::detachWorldEvent(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = worldEvents_.size();
    worldEvents_.erase(
        std::remove(worldEvents_.begin(), worldEvents_.end(), name),
        worldEvents_.end());
    if (worldEvents_.size() == before) return false;
    graphVersion_.fetch_add(1);
    return true;
}

int EditorState::addGraphNode(const std::string& asset,
                              wizengine::editor::NodeDesc node) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* a = findAsset(events_, asset);
    if (a == nullptr) return -1;
    node.id = a->nextNodeId++;
    const int id = node.id;
    a->desc.nodes.push_back(std::move(node));
    a->dirty = true;
    graphVersion_.fetch_add(1);
    return id;
}

bool EditorState::updateGraphNode(const std::string& asset, int id,
                                  const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* a = findAsset(events_, asset);
    if (a == nullptr) return false;
    for (auto& n : a->desc.nodes) {
        if (n.id != id) continue;
        // 種類と id は変えさせない（種類が変わると target の意味とワイヤーの
        // 向きが崩れる。作り直したほうが安全）。
        wizengine::editor::NodeDesc next =
            wizengine::editor::clampNode(wizengine::editor::nodeFromJson(patch, n));
        next.id = n.id;
        next.kind = n.kind;
        n = next;
        a->dirty = true;
        graphVersion_.fetch_add(1);
        return true;
    }
    return false;
}

bool EditorState::removeGraphNode(const std::string& asset, int id) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* a = findAsset(events_, asset);
    if (a == nullptr) return false;
    auto& nodes = a->desc.nodes;
    const std::size_t before = nodes.size();
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(),
                               [id](const wizengine::editor::NodeDesc& n) {
                                   return n.id == id;
                               }),
                nodes.end());
    if (nodes.size() == before) return false;
    auto& wires = a->desc.wires;
    wires.erase(std::remove_if(wires.begin(), wires.end(),
                               [id](const wizengine::editor::WireDesc& w) {
                                   return w.from == id || w.to == id;
                               }),
                wires.end());
    a->dirty = true;
    graphVersion_.fetch_add(1);
    return true;
}

bool EditorState::addGraphWire(const std::string& asset, int from, int to) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* st = findAsset(events_, asset);
    if (st == nullptr) return false;
    // 両端が存在し、from がトリガー・to がアクションであること。UI も同じ
    // 制約で描くが、リクエストは誰でも作れるので判定はここが持つ。
    const wizengine::editor::NodeDesc* a = nullptr;
    const wizengine::editor::NodeDesc* b = nullptr;
    for (const auto& n : st->desc.nodes) {
        if (n.id == from) a = &n;
        if (n.id == to) b = &n;
    }
    if (!a || !b) return false;
    if (!wizengine::editor::nodeIsTrigger(a->kind)) return false;
    if (wizengine::editor::nodeIsTrigger(b->kind)) return false;
    for (const auto& w : st->desc.wires) {
        if (w.from == from && w.to == to) return false;  // 二重線は張らない
    }
    st->desc.wires.push_back({from, to});
    st->dirty = true;
    graphVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeGraphWire(const std::string& asset, int from, int to) {
    std::lock_guard<std::mutex> lk(mutex_);
    EventAssetState* st = findAsset(events_, asset);
    if (st == nullptr) return false;
    auto& wires = st->desc.wires;
    const std::size_t before = wires.size();
    wires.erase(std::remove_if(wires.begin(), wires.end(),
                               [from, to](const wizengine::editor::WireDesc& w) {
                                   return w.from == from && w.to == to;
                               }),
                wires.end());
    if (wires.size() == before) return false;
    st->dirty = true;
    graphVersion_.fetch_add(1);
    return true;
}

// ---- 計算式アセット ---------------------------------------------------------
namespace {
// 型を名指ししない（FormulaAssetState は private）ようテンプレートで受ける。
template <typename T>
T* findFormula(std::vector<T>& list, const std::string& name) {
    for (auto& a : list) {
        if (a.desc.name == name) return &a;
    }
    return nullptr;
}
}  // namespace

std::vector<wizengine::formula::FormulaGraphDesc> EditorState::formulaAssets() const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<wizengine::formula::FormulaGraphDesc> out;
    out.reserve(formulas_.size());
    for (const auto& a : formulas_) out.push_back(a.desc);
    return out;
}

bool EditorState::hasFormulaAsset(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& a : formulas_) {
        if (a.desc.name == name) return true;
    }
    return false;
}

void EditorState::setFormulaAssets(
    std::vector<wizengine::formula::FormulaGraphDesc> assets) {
    std::lock_guard<std::mutex> lk(mutex_);
    formulas_.clear();
    for (auto& d : assets) {
        FormulaAssetState st;
        for (const auto& n : d.nodes) {
            if (n.id >= st.nextNodeId) st.nextNodeId = n.id + 1;
        }
        st.desc = std::move(d);
        formulas_.push_back(std::move(st));
    }
    formulaVersion_.fetch_add(1);
}

bool EditorState::addFormulaAsset(wizengine::formula::FormulaGraphDesc graph) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (graph.name.empty() || findFormula(formulas_, graph.name) != nullptr) return false;
    FormulaAssetState st;
    for (const auto& n : graph.nodes) {
        if (n.id >= st.nextNodeId) st.nextNodeId = n.id + 1;
    }
    st.desc = std::move(graph);
    formulas_.push_back(std::move(st));
    formulaVersion_.fetch_add(1);
    return true;
}

bool EditorState::replaceFormulaAsset(wizengine::formula::FormulaGraphDesc graph) {
    if (graph.name.empty()) return false;
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState st;
    for (const auto& n : graph.nodes) {
        if (n.id >= st.nextNodeId) st.nextNodeId = n.id + 1;
    }
    st.desc = std::move(graph);
    FormulaAssetState* have = findFormula(formulas_, st.desc.name);
    // 中身を差し替えてもグローバル（ライブラリ）の印は残す（数式で書き直した
    // グローバルの計算式が、黙ってローカルへ落ちないように）。
    if (have && st.desc.file.empty()) st.desc.file = have->desc.file;
    if (have) *have = std::move(st);
    else formulas_.push_back(std::move(st));
    formulaVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeFormulaAsset(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = formulas_.size();
    formulas_.erase(std::remove_if(formulas_.begin(), formulas_.end(),
                                   [&name](const FormulaAssetState& a) {
                                       return a.desc.name == name;
                                   }),
                    formulas_.end());
    if (formulas_.size() == before) return false;
    formulaVersion_.fetch_add(1);
    return true;
}

namespace {
// ノード / ワイヤーを直接直した計算式はノードが正になる: テキストを捨て、テキストから
// 起こしたときだけの派生物（関数の呼び出しの境目）も捨てる（直したグラフと合わなくなる）。
void detachFormulaText(wizengine::formula::FormulaGraphDesc& g) {
    g.source.clear();
    g.groups.clear();
    for (auto& n : g.nodes) {  // 名前とコメント（label / note）は残す
        n.group.clear();
        n.section.clear();
        n.line = 0;
    }
}
}  // namespace

int EditorState::addFormulaNode(const std::string& asset,
                                wizengine::formula::FormulaNodeDesc node) {
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState* a = findFormula(formulas_, asset);
    if (a == nullptr || !wizengine::formula::formulaKind(node.kind)) return -1;
    node.id = a->nextNodeId++;
    const int id = node.id;
    a->desc.nodes.push_back(std::move(node));
    detachFormulaText(a->desc);  // グラフを直接変えたら元のテキストはもう合わない
    formulaVersion_.fetch_add(1);
    return id;
}

bool EditorState::updateFormulaNode(const std::string& asset, int id,
                                    const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState* a = findFormula(formulas_, asset);
    if (a == nullptr) return false;
    for (auto& n : a->desc.nodes) {
        if (n.id != id) continue;
        wizengine::formula::FormulaNodeDesc next = wizengine::editor::clampFormulaNode(
            wizengine::editor::formulaNodeFromJson(patch, n));
        next.id = n.id;
        next.kind = n.kind;  // 種類はポート数を決めるので変えさせない
        if (!a->desc.source.empty()) {  // テキストの式の名前とコメントはテキストが持つ
            next.label = n.label;
            next.note = n.note;
        }
        // 位置だけの移動なら元のテキストを保つ（中身は変わらない）。
        if (next.name != n.name || next.params != n.params) detachFormulaText(a->desc);
        n = next;
        formulaVersion_.fetch_add(1);
        return true;
    }
    return false;
}

bool EditorState::removeFormulaNode(const std::string& asset, int id) {
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState* a = findFormula(formulas_, asset);
    if (a == nullptr) return false;
    auto& nodes = a->desc.nodes;
    const std::size_t before = nodes.size();
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(),
                               [id](const wizengine::formula::FormulaNodeDesc& n) {
                                   return n.id == id;
                               }),
                nodes.end());
    if (nodes.size() == before) return false;
    auto& wires = a->desc.wires;
    wires.erase(std::remove_if(wires.begin(), wires.end(),
                               [id](const wizengine::formula::FormulaWireDesc& w) {
                                   return w.from == id || w.to == id;
                               }),
                wires.end());
    detachFormulaText(a->desc);
    formulaVersion_.fetch_add(1);
    return true;
}

bool EditorState::addFormulaWire(const std::string& asset,
                                 const wizengine::formula::FormulaWireDesc& w) {
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState* st = findFormula(formulas_, asset);
    if (st == nullptr || w.from == w.to) return false;
    const wizengine::formula::FormulaNodeDesc* a = nullptr;
    const wizengine::formula::FormulaNodeDesc* b = nullptr;
    for (const auto& n : st->desc.nodes) {
        if (n.id == w.from) a = &n;
        if (n.id == w.to) b = &n;
    }
    if (!a || !b) return false;
    const auto* ak = wizengine::formula::formulaKind(a->kind);
    const auto* bk = wizengine::formula::formulaKind(b->kind);
    if (!ak || !bk) return false;
    if (w.fromPort < 0 || w.fromPort >= ak->outputs || w.port < 0 || w.port >= bk->inputs) {
        return false;
    }
    // 循環の検査: to から from へ辿り着けるなら、この線で輪になる。
    // delay（単位遅延）へ入る線は同じティックの依存ではないので辿らない
    // = delay を挟んだフィードバックは組める（Formula の整列と同じ規則）。
    auto breaks = [&st](int id) {
        for (const auto& n : st->desc.nodes) {
            if (n.id == id) return wizengine::formula::formulaBreaksFeedback(n.kind);
        }
        return false;
    };
    if (!wizengine::formula::formulaBreaksFeedback(b->kind)) {
        std::vector<int> stack{w.to};
        std::vector<int> seen;
        while (!stack.empty()) {
            const int cur = stack.back();
            stack.pop_back();
            if (cur == w.from) return false;
            if (std::find(seen.begin(), seen.end(), cur) != seen.end()) continue;
            seen.push_back(cur);
            for (const auto& e : st->desc.wires) {
                if (e.from == cur && !breaks(e.to)) stack.push_back(e.to);
            }
        }
    }
    auto& wires = st->desc.wires;
    // 同じ入力ポートは 1 本だけ: 古い線は張り替える。
    wires.erase(std::remove_if(wires.begin(), wires.end(),
                               [&w](const wizengine::formula::FormulaWireDesc& e) {
                                   return e.to == w.to && e.port == w.port;
                               }),
                wires.end());
    wires.push_back(w);
    detachFormulaText(st->desc);
    formulaVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeFormulaWire(const std::string& asset,
                                    const wizengine::formula::FormulaWireDesc& w) {
    std::lock_guard<std::mutex> lk(mutex_);
    FormulaAssetState* st = findFormula(formulas_, asset);
    if (st == nullptr) return false;
    auto& wires = st->desc.wires;
    const std::size_t before = wires.size();
    wires.erase(std::remove_if(wires.begin(), wires.end(),
                               [&w](const wizengine::formula::FormulaWireDesc& e) {
                                   return e.from == w.from && e.fromPort == w.fromPort &&
                                          e.to == w.to && e.port == w.port;
                               }),
                wires.end());
    if (wires.size() == before) return false;
    detachFormulaText(st->desc);
    formulaVersion_.fetch_add(1);
    return true;
}

// ---- 制御器 -------------------------------------------------------------------
std::vector<wizengine::editor::ControllerDesc> EditorState::controllers() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return controllers_;
}

void EditorState::setControllers(std::vector<wizengine::editor::ControllerDesc> list) {
    std::lock_guard<std::mutex> lk(mutex_);
    controllers_.clear();
    for (auto& c : list) {
        c = wizengine::editor::clampController(c);
        bool dup = false;
        for (const auto& have : controllers_) dup = dup || have.formula == c.formula;
        if (!dup && !c.formula.empty()) controllers_.push_back(std::move(c));
    }
    controlVersion_.fetch_add(1);
}

bool EditorState::addController(const wizengine::editor::ControllerDesc& in) {
    const wizengine::editor::ControllerDesc c = wizengine::editor::clampController(in);
    if (c.formula.empty()) return false;
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& have : controllers_) {
        if (have.formula == c.formula) return false;
    }
    controllers_.push_back(c);
    controlVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeController(const std::string& formula) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = controllers_.size();
    controllers_.erase(std::remove_if(controllers_.begin(), controllers_.end(),
                                      [&](const wizengine::editor::ControllerDesc& c) {
                                          return c.formula == formula;
                                      }),
                       controllers_.end());
    if (controllers_.size() == before) return false;
    controlVersion_.fetch_add(1);
    return true;
}

bool EditorState::updateController(const std::string& formula, const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& c : controllers_) {
        if (c.formula != formula) continue;
        nlohmann::json p = patch;
        p.erase("formula");  // 付け替えは remove + add
        c = wizengine::editor::controllerFromJson(p, c);
        controlVersion_.fetch_add(1);
        return true;
    }
    return false;
}

// ---- 制御器のパラメータ -------------------------------------------------------
std::vector<wizengine::editor::ParamDesc> EditorState::params() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return params_;
}

void EditorState::setParams(std::vector<wizengine::editor::ParamDesc> list) {
    std::lock_guard<std::mutex> lk(mutex_);
    params_.clear();
    for (auto& p : list) {
        p = wizengine::editor::clampParam(p);
        bool dup = false;
        for (const auto& have : params_) dup = dup || have.name == p.name;
        if (!dup && !p.name.empty()) params_.push_back(std::move(p));
    }
    paramVersion_.fetch_add(1);
}

bool EditorState::addParam(const wizengine::editor::ParamDesc& in) {
    const wizengine::editor::ParamDesc p = wizengine::editor::clampParam(in);
    if (p.name.empty()) return false;
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& have : params_) {
        if (have.name == p.name) return false;
    }
    params_.push_back(p);
    paramVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeParam(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = params_.size();
    params_.erase(std::remove_if(params_.begin(), params_.end(),
                                 [&](const wizengine::editor::ParamDesc& p) {
                                     return p.name == name;
                                 }),
                  params_.end());
    if (params_.size() == before) return false;
    paramVersion_.fetch_add(1);
    return true;
}

bool EditorState::updateParam(const std::string& name, const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& p : params_) {
        if (p.name != name) continue;
        nlohmann::json q = patch;
        q.erase("name");  // 改名は remove + add
        p = wizengine::editor::paramFromJson(q, p);
        // 並び替え（move = -1 で前へ、+1 で後ろへ。制御盤のカードの順）。
        if (patch.contains("move") && patch["move"].is_number_integer()) {
            const std::size_t i = std::size_t(&p - params_.data());
            const long to = long(i) + (patch["move"].get<int>() < 0 ? -1 : 1);
            if (to >= 0 && std::size_t(to) < params_.size()) {
                std::swap(params_[i], params_[std::size_t(to)]);
            }
        }
        paramVersion_.fetch_add(1);
        return true;
    }
    return false;
}

void EditorState::setParamValues(const std::map<std::string, double>& values) {
    std::lock_guard<std::mutex> lk(mutex_);
    bool changed = false;
    for (auto& p : params_) {
        const auto it = values.find(p.name);
        if (it == values.end()) continue;
        wizengine::editor::ParamDesc q = p;
        q.value = it->second;
        q = wizengine::editor::clampParam(q);
        if (q.value != p.value) {
            p.value = q.value;
            changed = true;
        }
    }
    if (changed) paramVersion_.fetch_add(1);
}

// ---- 時系列の表（CSV）----------------------------------------------------------
std::vector<wizengine::editor::TableDesc> EditorState::tables() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return tables_;
}

void EditorState::setTables(std::vector<wizengine::editor::TableDesc> list) {
    std::lock_guard<std::mutex> lk(mutex_);
    tables_.clear();
    for (auto& t : list) {
        t = wizengine::editor::clampTable(t);
        bool dup = false;
        for (const auto& have : tables_) dup = dup || have.name == t.name;
        if (dup || t.name.empty()) continue;
        if (tables_.size() >= wizengine::editor::kMaxTables) break;
        tables_.push_back(std::move(t));
    }
    tableVersion_.fetch_add(1);
}

bool EditorState::setTableFile(const std::string& name, const std::string& file) {
    if (!wizengine::editor::tableFileAllowed(file)) return false;
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& t : tables_) {
        if (t.name != name) continue;
        t.file = file;
        tableVersion_.fetch_add(1);
        return true;
    }
    return false;
}

// ---- 組ごとの置き直し -------------------------------------------------------------
std::vector<wizengine::editor::JumpDesc> EditorState::jumps() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return jumps_;
}

void EditorState::setJumps(std::vector<wizengine::editor::JumpDesc> list) {
    std::lock_guard<std::mutex> lk(mutex_);
    jumps_ = std::move(list);
}

// ---- 遊星歯車式 AT ---------------------------------------------------------------
std::vector<wizengine::transmission::AtDesc> EditorState::transmissions() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return transmissions_;
}

void EditorState::setTransmissions(std::vector<wizengine::transmission::AtDesc> list) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        transmissions_ = std::move(list);
    }
    transmissionVersion_.fetch_add(1);
}

// ---- 制御盤のグラフ -------------------------------------------------------------
std::vector<wizengine::editor::ChartDesc> EditorState::charts() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return charts_;
}

void EditorState::setCharts(std::vector<wizengine::editor::ChartDesc> list) {
    std::lock_guard<std::mutex> lk(mutex_);
    charts_.clear();
    for (auto& c : list) charts_.push_back(wizengine::editor::clampChart(c));
    if (charts_.size() > 32) charts_.resize(32);
}

void EditorState::addChart(const wizengine::editor::ChartDesc& c) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (charts_.size() >= 32) return;
    charts_.push_back(wizengine::editor::clampChart(c));
}

bool EditorState::removeChart(int index) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (index < 0 || std::size_t(index) >= charts_.size()) return false;
    charts_.erase(charts_.begin() + index);
    return true;
}

bool EditorState::updateChart(int index, const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (index < 0 || std::size_t(index) >= charts_.size()) return false;
    charts_[std::size_t(index)] =
        wizengine::editor::chartFromJson(patch, charts_[std::size_t(index)]);
    // 並び替え（move = -1 で前へ、+1 で後ろへ）。
    if (patch.contains("move") && patch["move"].is_number_integer()) {
        const int to = index + (patch["move"].get<int>() < 0 ? -1 : 1);
        if (to >= 0 && std::size_t(to) < charts_.size()) {
            std::swap(charts_[std::size_t(index)], charts_[std::size_t(to)]);
        }
    }
    return true;
}

// ---- プレハブ -----------------------------------------------------------------
std::vector<wizengine::editor::PrefabDesc> EditorState::prefabAssets() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return prefabs_;
}

bool EditorState::hasPrefabAsset(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& p : prefabs_) {
        if (p.name == name) return true;
    }
    return false;
}

bool EditorState::prefabAsset(const std::string& name,
                              wizengine::editor::PrefabDesc& out) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& p : prefabs_) {
        if (p.name == name) {
            out = p;
            return true;
        }
    }
    return false;
}

void EditorState::setPrefabAssets(std::vector<wizengine::editor::PrefabDesc> assets) {
    std::lock_guard<std::mutex> lk(mutex_);
    prefabs_ = std::move(assets);
    prefabVersion_.fetch_add(1);
}

bool EditorState::addPrefabAsset(wizengine::editor::PrefabDesc prefab) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (prefab.name.empty()) return false;
    for (const auto& p : prefabs_) {
        if (p.name == prefab.name) return false;
    }
    prefabs_.push_back(std::move(prefab));
    prefabVersion_.fetch_add(1);
    return true;
}

bool EditorState::removePrefabAsset(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = prefabs_.size();
    prefabs_.erase(std::remove_if(prefabs_.begin(), prefabs_.end(),
                                  [&name](const wizengine::editor::PrefabDesc& p) {
                                      return p.name == name;
                                  }),
                   prefabs_.end());
    if (prefabs_.size() == before) return false;
    prefabVersion_.fetch_add(1);
    return true;
}

namespace {
wizengine::editor::PrefabDesc* findPrefab(std::vector<wizengine::editor::PrefabDesc>& list,
                                          const std::string& name) {
    for (auto& p : list) {
        if (p.name == name) return &p;
    }
    return nullptr;
}
}  // namespace

int EditorState::addPart(const std::string& prefab, wizengine::editor::PartDesc part) {
    std::lock_guard<std::mutex> lk(mutex_);
    wizengine::editor::PrefabDesc* p = findPrefab(prefabs_, prefab);
    if (!p || p->parts.size() >= 256) return -1;
    p->parts.push_back(wizengine::editor::clampPart(std::move(part)));
    prefabVersion_.fetch_add(1);
    return int(p->parts.size()) - 1;
}

bool EditorState::updatePart(const std::string& prefab, int index,
                             const nlohmann::json& patch) {
    std::lock_guard<std::mutex> lk(mutex_);
    wizengine::editor::PrefabDesc* p = findPrefab(prefabs_, prefab);
    if (!p || index < 0 || std::size_t(index) >= p->parts.size()) return false;
    p->parts[std::size_t(index)] = wizengine::editor::clampPart(
        wizengine::editor::partFromJson(patch, p->parts[std::size_t(index)]));
    prefabVersion_.fetch_add(1);
    return true;
}

bool EditorState::setPartTransform(const std::string& prefab, int index,
                                   const wizengine::editor::Vec3d* pos,
                                   const wizengine::editor::Vec3d* rot,
                                   const wizengine::editor::Vec3d* size) {
    std::lock_guard<std::mutex> lk(mutex_);
    wizengine::editor::PrefabDesc* p = findPrefab(prefabs_, prefab);
    if (!p || index < 0 || std::size_t(index) >= p->parts.size()) return false;
    wizengine::editor::PartDesc& part = p->parts[std::size_t(index)];
    if (pos) part.position = *pos;
    if (rot) part.rotation = *rot;
    if (size) part.size = *size;
    part = wizengine::editor::clampPart(part);
    prefabVersion_.fetch_add(1);
    return true;
}

bool EditorState::removePart(const std::string& prefab, int index) {
    std::lock_guard<std::mutex> lk(mutex_);
    wizengine::editor::PrefabDesc* p = findPrefab(prefabs_, prefab);
    if (!p || index < 0 || std::size_t(index) >= p->parts.size()) return false;
    p->parts.erase(p->parts.begin() + index);
    prefabVersion_.fetch_add(1);
    return true;
}

bool EditorState::partDesc(const std::string& prefab, int index,
                           wizengine::editor::PartDesc& out) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& p : prefabs_) {
        if (p.name != prefab) continue;
        if (index < 0 || std::size_t(index) >= p.parts.size()) return false;
        out = p.parts[std::size_t(index)];
        return true;
    }
    return false;
}

// ---- ノード＆ビーム構造 ----------------------------------------------------------
std::vector<wizengine::nodebeam::NodeBeamDesc> EditorState::nodeBeamAssets() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return nodeBeams_;
}

bool EditorState::hasNodeBeamAsset(const std::string& name) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& d : nodeBeams_) {
        if (d.name == name) return true;
    }
    return false;
}

bool EditorState::nodeBeamAsset(const std::string& name,
                                wizengine::nodebeam::NodeBeamDesc& out) const {
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& d : nodeBeams_) {
        if (d.name != name) continue;
        out = d;
        return true;
    }
    return false;
}

void EditorState::setNodeBeamAssets(std::vector<wizengine::nodebeam::NodeBeamDesc> assets) {
    std::lock_guard<std::mutex> lk(mutex_);
    nodeBeams_ = std::move(assets);
    nodeBeamVersion_.fetch_add(1);
}

bool EditorState::addNodeBeamAsset(wizengine::nodebeam::NodeBeamDesc d) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (d.name.empty()) return false;
    for (const auto& x : nodeBeams_) {
        if (x.name == d.name) return false;
    }
    nodeBeams_.push_back(std::move(d));
    nodeBeamVersion_.fetch_add(1);
    return true;
}

bool EditorState::removeNodeBeamAsset(const std::string& name) {
    std::lock_guard<std::mutex> lk(mutex_);
    const std::size_t before = nodeBeams_.size();
    nodeBeams_.erase(std::remove_if(nodeBeams_.begin(), nodeBeams_.end(),
                                    [&name](const wizengine::nodebeam::NodeBeamDesc& d) {
                                        return d.name == name;
                                    }),
                     nodeBeams_.end());
    if (nodeBeams_.size() == before) return false;
    nodeBeamVersion_.fetch_add(1);
    return true;
}

bool EditorState::replaceNodeBeamAsset(const wizengine::nodebeam::NodeBeamDesc& d) {
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& x : nodeBeams_) {
        if (x.name != d.name) continue;
        const std::string file = x.file;
        x = d;
        x.file = file;
        nodeBeamVersion_.fetch_add(1);
        return true;
    }
    return false;
}

void EditorState::noteNodeFired(const std::string& asset, int id) {
    std::lock_guard<std::mutex> lk(mutex_);
    ++fireCounts_[{asset, id}];
}

void EditorState::clearNodeFireCounts() {
    std::lock_guard<std::mutex> lk(mutex_);
    fireCounts_.clear();
}

std::map<std::pair<std::string, int>, int> EditorState::nodeFireCounts() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return fireCounts_;
}

wizengine::editor::SimSettings EditorState::sim() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return sim_;
}

void EditorState::setSim(const wizengine::editor::SimSettings& s) {
    std::lock_guard<std::mutex> lk(mutex_);
    sim_ = s;
}

wizengine::editor::GizmoSettings EditorState::gizmo() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return gizmo_;
}

void EditorState::setGizmo(const wizengine::editor::GizmoSettings& g) {
    std::lock_guard<std::mutex> lk(mutex_);
    gizmo_ = g;
}

void EditorState::setViewMarks(const wizengine::editor::ViewMarks& marks) {
    std::lock_guard<std::mutex> lk(mutex_);
    gizmo_.marks = marks;
}

void EditorState::setStatus(std::string text) {
    std::lock_guard<std::mutex> lk(mutex_);
    status_ = std::move(text);
    ++statusSeq_;  // 文を書いてから進める（statusSeq() の約束）
}

std::string EditorState::status() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return status_;
}

void EditorState::setSceneFile(std::string name) {
    std::lock_guard<std::mutex> lk(mutex_);
    sceneFile_ = std::move(name);
}

std::string EditorState::sceneFile() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return sceneFile_;
}

void EditorState::setAiBaseline(std::string xml) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        aiBaseline_ = std::move(xml);
    }
    aiBaselineSeq_.fetch_add(1);  // 中身を書いてから進める（番号が新しいのに中身が古い、を起こさない）
}

std::string EditorState::aiBaseline() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return aiBaseline_;
}

std::vector<std::string> EditorState::sceneFiles() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return files_;
}

void EditorState::refreshSceneFiles() {
    // .xml が今の形式、.json は旧形式（読み込みのみ）。一覧に出す名前は拡張子を
    // 落としたもの（同名の新旧が両方あってもタイルは 1 個 = 読み込みは .xml を先に見る）。
    // サブフォルダに置いたシーンも名前で引く（core/AssetFind）。
    std::vector<std::string> found;
    for (const char* ext : {".xml", ".json"}) {
        for (const auto& entry : wizengine::listAssetsByStem("scenes", ext)) {
            found.push_back(entry.first);
        }
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    {
        std::lock_guard<std::mutex> lk(mutex_);
        files_.swap(found);
    }
    bumpAssetTree();
}

std::vector<std::string> EditorState::eventLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return eventLibrary_;
}

void EditorState::refreshEventLibrary() {
    // 名前に使えない文字のファイル（手で置いた物）は一覧に出さない（規則は
    // scene/SharedAssetFile の listLibrary）。
    std::vector<std::string> found =
        wizengine::sharedasset::listLibrary(kEventLibraryDir, kEventLibraryExt);
    std::lock_guard<std::mutex> lk(mutex_);
    eventLibrary_.swap(found);
}

namespace {
// 計算式・プレハブのライブラリの置き場（assets/<フォルダ>/<名前>.xml）。一覧と道の
// 規則は scene/SharedAssetFile の listLibrary / libraryFile（イベントと共用）。
constexpr const char* kFormulaLibraryDir = "formulas";
constexpr const char* kPrefabLibraryDir = "prefabs";
constexpr const char* kNodeBeamLibraryDir = "nodebeams";
constexpr const char* kLibraryXmlExt = ".xml";

// assets/ 以下の .glb / .gltf と、ガウシアンスプラッティングの .ply（assets/ 相対、
// / 区切り）。.ply は見出しを見て 3DGS のものだけ（ただの点群・メッシュの PLY は
// 置いても読めないので出さない）。実行時のファイル置き場（web など）は見ない。
// 多すぎる環境で一覧が膨れないよう 2000 件で打ち切る。
std::vector<std::string> listMeshFiles() {
    std::vector<std::string> found;
    std::error_code ec;
    const std::filesystem::path root(wizengine::kAssetRoot);
    if (!std::filesystem::exists(root, ec)) return found;
    static const char* kSkip[] = {"web", "scenes", EditorState::kEventLibraryDir,
                                  kFormulaLibraryDir, kPrefabLibraryDir, kNodeBeamLibraryDir,
                                  "terrains",
                                  "materials"};
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        const auto& entry = *it;
        if (it.depth() == 0 && entry.is_directory(ec)) {
            const std::string top = entry.path().filename().string();
            bool skip = false;
            for (const char* s : kSkip) skip = skip || top == s;
            if (skip) {
                it.disable_recursion_pending();
                continue;
            }
        }
        if (!entry.is_regular_file(ec)) continue;
        const std::string ext = wizengine::toLowerAscii(entry.path().extension().string());
        if (ext == ".ply") {
            std::vector<std::uint8_t> head;
            std::string reason;
            if (!wizengine::readFileHead(entry.path(), 8192, head, reason) ||
                !wizengine::splat::looksLikeSplatPly(head.data(), head.size(), reason)) {
                continue;
            }
        } else if (ext != ".glb" && ext != ".gltf") {
            continue;
        }
        std::string rel = std::filesystem::relative(entry.path(), root, ec).generic_string();
        if (ec || rel.empty() || !wizengine::editor::assetFileAllowed(rel)) continue;
        found.push_back(rel);
        if (found.size() >= 2000) break;
    }
    std::sort(found.begin(), found.end());
    return found;
}
}  // namespace

std::vector<std::string> EditorState::formulaLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return formulaLibrary_;
}
std::vector<std::string> EditorState::prefabLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return prefabLibrary_;
}
std::vector<std::string> EditorState::nodeBeamLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return nodeBeamLibrary_;
}
std::vector<std::string> EditorState::meshLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return meshLibrary_;
}
std::vector<std::string> EditorState::uiLibrary() const {
    std::lock_guard<std::mutex> lk(mutex_);
    return uiLibrary_;
}

void EditorState::refreshLibraries() {
    refreshEventLibrary();
    std::vector<std::string> f =
        wizengine::sharedasset::listLibrary(kFormulaLibraryDir, kLibraryXmlExt);
    std::vector<std::string> p =
        wizengine::sharedasset::listLibrary(kPrefabLibraryDir, kLibraryXmlExt);
    std::vector<std::string> nb =
        wizengine::sharedasset::listLibrary(kNodeBeamLibraryDir, kLibraryXmlExt);
    std::vector<std::string> m = listMeshFiles();
    std::vector<std::string> u = wizengine::uifiles::listLibrary();
    std::lock_guard<std::mutex> lk(mutex_);
    formulaLibrary_.swap(f);
    prefabLibrary_.swap(p);
    nodeBeamLibrary_.swap(nb);
    meshLibrary_.swap(m);
    uiLibrary_.swap(u);
    assetTreeVersion_.fetch_add(1);
}

std::string EditorState::formulaLibraryFile(const std::string& name) {
    return wizengine::sharedasset::libraryFile(kFormulaLibraryDir, name, kLibraryXmlExt);
}

std::string EditorState::prefabLibraryFile(const std::string& name) {
    return wizengine::sharedasset::libraryFile(kPrefabLibraryDir, name, kLibraryXmlExt);
}

std::string EditorState::nodeBeamLibraryFile(const std::string& name) {
    return wizengine::sharedasset::libraryFile(kNodeBeamLibraryDir, name, kLibraryXmlExt);
}

std::string EditorState::eventLibraryFile(const std::string& name) {
    return wizengine::sharedasset::libraryFile(kEventLibraryDir, name, kEventLibraryExt);
}

std::string EditorState::scenesDir() {
    // 実行時に読むものは全部 assets/ 以下、という既存の約束に合わせる。
    return wizengine::assetPath("scenes");
}

std::string EditorState::scenePath(const std::string& name) {
    const std::string safe = sanitizeSceneName(name);
    if (safe.empty()) return {};
    // サブフォルダに置いたシーンも名前で引く。無ければ assets/scenes の直下（新しく保存）。
    return wizengine::assetPath(wizengine::resolveAssetByStem("scenes", safe, ".xml"));
}

std::string EditorState::legacyScenePath(const std::string& name) {
    const std::string safe = sanitizeSceneName(name);
    if (safe.empty()) return {};
    return wizengine::assetPath(wizengine::resolveAssetByStem("scenes", safe, ".json"));
}

bool EditorState::readJson(const std::string& path, nlohmann::json& doc,
                           std::string& reason) {
    std::string text;
    if (!wizengine::sharedasset::readTextFile(path, text, reason)) return false;
    doc = nlohmann::json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        reason = "not readable as JSON: " + path;
        return false;
    }
    return true;
}

