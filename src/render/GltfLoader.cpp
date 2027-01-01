#include "render/GltfLoader.h"
#include "core/Log.h"

#include "core/AssetError.h"
#include "core/FileBytes.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

#include <filament/Box.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/Engine.h>
#include <filament/RenderableManager.h>
#include <filament/Scene.h>
#include <filament/TransformManager.h>
#include <utils/EntityManager.h>
#include <utils/NameComponentManager.h>

#ifdef WIZ_HAVE_GLTFIO
#include <gltfio/Animator.h>
#include <gltfio/AssetLoader.h>
#include <gltfio/FilamentInstance.h>
#include <gltfio/ResourceLoader.h>
#include <gltfio/TextureProvider.h>
#include <gltfio/materials/uberarchive.h>
#endif

namespace wizengine {

#ifdef WIZ_HAVE_GLTFIO

GltfLoader::GltfLoader(filament::Engine& engine, filament::Scene& scene)
    : engine_(engine), scene_(scene) {
    // Ubershader materials: one prebuilt archive covering the glTF material
    // model, so no material compilation is needed at load time.
    materials_ = filament::gltfio::createUbershaderProvider(
        &engine_, UBERARCHIVE_DEFAULT_DATA, UBERARCHIVE_DEFAULT_SIZE);

    filament::gltfio::AssetConfiguration config{};
    config.engine = &engine_;
    config.materials = materials_;
    config.entities = &utils::EntityManager::get();
    // ノードに glTF の名前を付ける（setInstanceNodeTransform が名前で引く）。
    names_ = new utils::NameComponentManager(utils::EntityManager::get());
    config.names = names_;
    loader_ = filament::gltfio::AssetLoader::create(config);
}

GltfLoader::~GltfLoader() {
    // 動的に作った実体のエンティティも外してからアセットを壊す
    // （getEntities が後から作った実体を含むかは版に依るので、両方外す。
    // シーンに無いエンティティの remove は無害）。
    for (auto* inst : instances_) {
        if (inst) scene_.removeEntities(inst->getEntities(), inst->getEntityCount());
    }
    for (auto& m : models_) {
        if (!m.asset) continue;
        scene_.removeEntities(m.asset->getEntities(), m.asset->getEntityCount());
        loader_->destroyAsset(m.asset);
        for (auto* copy : m.copies) {
            scene_.removeEntities(copy->getEntities(), copy->getEntityCount());
            loader_->destroyAsset(copy);
        }
    }
    models_.clear();
    filament::gltfio::AssetLoader::destroy(&loader_);
    delete materials_;
    delete names_;
}

std::size_t GltfLoader::loadModel(const std::string& pathIn) {
    const std::string path = wizengine::assetPath(pathIn);
    for (std::size_t i = 0; i < models_.size(); ++i) {
        if (models_[i].path == path) return i;  // 同じファイルは 1 回だけ
    }

    // 本体のファイル（.glb / .gltf）は UTF-8 のパスとして開く（日本語などを含む
    // パスも開ける）。ただし .gltf が参照する外部の bin / テクスチャは、下の
    // rc.gltfPath で gltfio に narrow の文字列として渡るので、日本語などを含む
    // パスでは開けないことがある。読めない・空なら止める。
    std::vector<uint8_t> bytes;
    std::string reason;
    const bool read = readFileBytes(utf8Path(path), kNoByteLimit, bytes, reason);
    if (!read || bytes.empty()) {
        throw wizengine::AssetError(path, "model file is missing or empty");
    }
    const std::size_t id = loadFromBytes(path, path, bytes.data(), bytes.size());
    models_[id].fromFile = true;
    return id;
}

std::size_t GltfLoader::loadModelFromMemory(const std::string& key, const std::uint8_t* data,
                                            std::size_t size) {
    for (std::size_t i = 0; i < models_.size(); ++i) {
        if (models_[i].path == key) return i;  // 同じ鍵は 1 回だけ
    }
    if (!data || size == 0) throw wizengine::AssetError(key, "model data is empty");
    // 外部のファイルは無い（GLB）ので、gltfPath は空。
    return loadFromBytes(key, std::string(), data, size);
}

filament::gltfio::FilamentAsset* GltfLoader::loadAsset(
    const std::string& path, const std::string& gltfPath, const std::uint8_t* data,
    std::size_t size, filament::gltfio::FilamentInstance*& first) {
    // インスタンス化アセットとして作る（あとから createInstance で実体を増やせるのは
    // この形だけ）。
    first = nullptr;
    filament::gltfio::FilamentAsset* asset = loader_->createInstancedAsset(
        data, static_cast<uint32_t>(size), &first, 1);
    if (!asset || !first) {
        throw wizengine::AssetError(path, "is not a readable glTF/GLB file");
    }

    // Resolve external buffers/images. gltfPath tells the loader where the
    // file lives so relative URIs in a .gltf resolve; .glb has none.
    filament::gltfio::ResourceConfiguration rc{};
    rc.engine = &engine_;
    rc.gltfPath = gltfPath.empty() ? nullptr : gltfPath.c_str();
    rc.normalizeSkinningWeights = true;
    // テクスチャの復号係は ResourceLoader が所有しない（gltfio/ResourceLoader.h:
    // 壊すのは呼び出し側で、ResourceLoader を壊した後）。ResourceLoader より先に
    // 宣言して、この関数を抜けるとき（成功でも例外でも）逆順 = 後から壊れるようにする。
    // 以前は delete しておらず、モデルを 1 つ読むたびに 3 個ずつ残っていた。
    std::unique_ptr<filament::gltfio::TextureProvider> pngProvider(
        filament::gltfio::createStbProvider(&engine_));
    std::unique_ptr<filament::gltfio::TextureProvider> jpegProvider(
        filament::gltfio::createStbProvider(&engine_));
    std::unique_ptr<filament::gltfio::TextureProvider> ktx2Provider(
        filament::gltfio::createKtx2Provider(&engine_));
    filament::gltfio::ResourceLoader resourceLoader(rc);
    resourceLoader.addTextureProvider("image/png", pngProvider.get());
    resourceLoader.addTextureProvider("image/jpeg", jpegProvider.get());
    resourceLoader.addTextureProvider("image/ktx2", ktx2Provider.get());
    if (!resourceLoader.loadResources(asset)) {
        // 作りかけのアセット（頂点バッファ・材質・エンティティ）を返してから投げる。
        // 返さないと、読めない .gltf を参照するシーンを読み直すたびに残る。
        loader_->destroyAsset(asset);
        throw wizengine::AssetError(
            path, "buffers or textures referenced by the model could not be loaded");
    }

    scene_.addEntities(asset->getEntities(), asset->getEntityCount());
    // releaseSourceData() は呼ばない: インスタンス化アセットでは、元の glTF
    // （CPU 側のデータ）を捨てると createInstance が新しい実体を作れなくなる
    // （gltfio/FilamentAsset.h）。同じモデルの 2 つ目以降が作れず失敗していた。
    // 代わりに元のデータをモデル 1 種類につき 1 回ぶんメモリに持ち続ける。

    // 最初の実体はスケール 0 で隠しておく（姿勢は呼び出し側が入れる）。
    auto& tcm = engine_.getTransformManager();
    tcm.setTransform(tcm.getInstance(first->getRoot()),
                     filament::math::mat4f::scaling(filament::math::float3{0.0f}));
    return asset;
}

std::size_t GltfLoader::addInstance(filament::gltfio::FilamentInstance* inst,
                                    std::size_t modelId, bool morphReady) {
    instances_.push_back(inst);
    instanceModel_.push_back(modelId);
    morphReady_.push_back(morphReady ? 1 : 0);
    return instances_.size() - 1;
}

std::size_t GltfLoader::loadFromBytes(const std::string& path, const std::string& gltfPath,
                                      const std::uint8_t* data, std::size_t size) {
    filament::gltfio::FilamentInstance* first = nullptr;
    filament::gltfio::FilamentAsset* asset = loadAsset(path, gltfPath, data, size, first);

    Model m;
    m.asset = asset;
    m.path = path;
    const filament::Aabb box = asset->getBoundingBox();
    const filament::math::float3 extent = box.max - box.min;
    m.size = std::max(extent.x, std::max(extent.y, extent.z));

    // 最初の 1 実体は「まだ誰の物でもない」ので、空きとして登録（スケール 0 で見えない）。
    m.freeInstances.push_back(addInstance(first, models_.size(), true));

    models_.push_back(std::move(m));
    LOGI("model", "loaded '%s' (size %.4f)", path.c_str(),
         models_.back().size);
    return models_.size() - 1;
}

float GltfLoader::modelSize(std::size_t modelId) const {
    return modelId < models_.size() ? models_[modelId].size : 0.0f;
}

const std::vector<GltfClip>& GltfLoader::readClips(Model& m) {
    if (m.clips) return m.clips->clips;
    auto file = std::make_shared<GltfClipFile>();
    const auto* animator = m.asset->getInstance()->getAnimator();
    const std::size_t n = animator ? animator->getAnimationCount() : 0;
    // 動かすトラックとノードの並びは gltfio から取れないので、ファイルから読む。読んだ後に
    // 差し替わったファイル（数が合わない）は信じない。
    std::string reason;
    if (n > 0 && m.fromFile && (!readGltfClips(m.path, *file, reason) || file->clips.size() != n)) {
        *file = GltfClipFile{};
    }
    const bool known = file->clips.size() == n;
    file->clips.resize(n);
    std::string names;
    for (std::size_t i = 0; i < n; ++i) {
        GltfClip& c = file->clips[i];
        c.name = decodedGltfName(animator->getAnimationName(i));
        c.duration = animator->getAnimationDuration(i);
        if (!known) {
            // どのトラックを動かすか分からないうちは「ほかのどのクリップとも違う組」とみなす
            // （実体を使い回さず、モーフも動かすものとして扱う = 余計に作るだけで、絵は崩れない）。
            c.tracks.assign(1, 0xFFFFFFFFu - std::uint32_t(i));
            c.weights = true;
        }
        if (i < 20) names += (i ? ", " : "") + c.name;
    }
    if (n > 0) {
        LOGI("model", "'%s' has %d animation(s): %s%s", m.path.c_str(), int(n), names.c_str(),
             n > 20 ? ", ..." : "");
    }
    m.clips = std::move(file);
    return m.clips->clips;
}

int GltfLoader::clip(std::size_t modelId, const std::string& name) {
    if (modelId >= models_.size() || name.empty()) return -1;
    return findGltfClip(readClips(models_[modelId]), name);
}

bool GltfLoader::clipMovesMorphs(std::size_t modelId, int clip) {
    if (modelId >= models_.size() || clip < 0) return false;
    const auto& clips = readClips(models_[modelId]);
    return std::size_t(clip) < clips.size() && clips[std::size_t(clip)].weights;
}

// モーフの形を持つ実体を、ファイルを読み直して作る。作れなければ 1 回だけ警告して kInvalid。
std::size_t GltfLoader::createMorphCopy(std::size_t modelId) {
    Model& m = models_[modelId];
    std::string reason = "the model was not loaded from a file";
    if (m.fromFile) {
        std::vector<uint8_t> bytes;
        if (readFileBytes(utf8Path(m.path), kNoByteLimit, bytes, reason) && !bytes.empty()) {
            try {
                filament::gltfio::FilamentInstance* inst = nullptr;
                auto* asset = loadAsset(m.path, m.path, bytes.data(), bytes.size(), inst);
                m.copies.push_back(asset);
                // 読んだ後に差し替わったファイルだと番号がずれるので、数が合う物だけ使う。
                if (inst->getAnimator()->getAnimationCount() == m.clips->clips.size()) {
                    return addInstance(inst, modelId, true);
                }
                reason = "the file has changed since it was loaded";
            } catch (const wizengine::AssetError& e) {
                reason = e.what();
            }
        }
    }
    m.copyFailed = true;
    LOGW("model", "'%s': morph targets will not move on the second and later instances (%s)",
         m.path.c_str(), reason.c_str());
    return kInvalid;
}

std::size_t GltfLoader::createInstance(std::size_t modelId, int clip, bool morphs) {
    if (modelId >= models_.size()) return kInvalid;
    Model& m = models_[modelId];

    if (clip >= 0 || morphs) {
        bool needMorph = false;
        if ((morphs || clipMovesMorphs(modelId, clip)) && !m.copyFailed) {
            readClips(m);  // createMorphCopy がクリップの数を確かめる
            auto& rcm = engine_.getRenderableManager();
            const auto* inst = m.asset->getInstance();
            for (std::size_t i = 0; i < inst->getEntityCount() && !needMorph; ++i) {
                const auto ri = rcm.getInstance(inst->getEntities()[i]);
                needMorph = ri && rcm.getMorphTargetCount(ri) > 0;
            }
        }
        // 前に流したクリップの跡を残さずに流せる空きだけを使い回す。
        const auto takeFree = [&]() {
            for (std::size_t k = m.freeInstances.size(); k-- > 0;) {
                const std::size_t index = m.freeInstances[k];
                if (needMorph && !morphReady_[index]) continue;
                const auto p = playback_.find(index);
                if (p != playback_.end() && !p->second->covers(clip)) continue;
                m.freeInstances.erase(m.freeInstances.begin() + std::ptrdiff_t(k));
                return index;
            }
            return kInvalid;
        };
        std::size_t index = takeFree();
        if (index == kInvalid && needMorph) {
            index = createMorphCopy(modelId);
            if (index == kInvalid) {  // 読み直せない = モーフは諦めて骨だけ動かす
                needMorph = false;
                index = takeFree();
            }
        }
        if (index != kInvalid) return index;
    } else if (!m.freeInstances.empty()) {
        // 空き（release 済み）があれば再利用。姿勢は呼び出し側が毎フレーム
        // 入れるので、ここではスケール 0 のままでよい（原点で 1 フレーム光る
        // より、遅れて現れる方がまし）。
        const std::size_t index = m.freeInstances.back();
        m.freeInstances.pop_back();
        return index;
    }

    filament::gltfio::FilamentInstance* inst = loader_->createInstance(m.asset);
    if (!inst) return kInvalid;
    scene_.addEntities(inst->getEntities(), inst->getEntityCount());
    return addInstance(inst, modelId, false);
}

void GltfLoader::releaseInstance(std::size_t index) {
    if (index >= instances_.size()) return;
    auto& tcm = engine_.getTransformManager();
    tcm.setTransform(tcm.getInstance(instances_[index]->getRoot()),
                     filament::math::mat4f::scaling(
                         filament::math::float3{0.0f}));
    // 流していたアニメーションを静止の形へ戻す（次に静止で使う部品が途中の姿勢で現れない）。
    if (const auto it = playback_.find(index); it != playback_.end()) it->second->stop();
    // 二重 release を空きリストに二度積まない。
    auto& free = models_[instanceModel_[index]].freeInstances;
    if (std::find(free.begin(), free.end(), index) == free.end()) {
        free.push_back(index);
    }
    // 選択中のまま消えた実体の色を、次に使う人へ持ち越さない。
    if (restColors_.count(index)) setInstanceTint(index, filament::math::float3{0.0f}, 0.0f);
}

void GltfLoader::setInstanceTransform(std::size_t index,
                                      const filament::math::mat4f& transform) {
    if (index >= instances_.size()) return;
    auto& tcm = engine_.getTransformManager();
    tcm.setTransform(tcm.getInstance(instances_[index]->getRoot()), transform);
}

void GltfLoader::playInstance(std::size_t index, const ClipMotion& motion, double at, double fade) {
    if (index >= instances_.size() || !std::isfinite(at) || !std::isfinite(motion.start)) return;
    Model& m = models_[instanceModel_[index]];
    const auto& clips = readClips(m);
    if (motion.clip >= 0 && (std::size_t(motion.clip) >= clips.size() ||
                             !(clips[std::size_t(motion.clip)].duration > 0.0))) {
        return;
    }
    auto& p = playback_[index];
    if (!p) p = std::make_unique<GltfPlayback>(engine_, *instances_[index], m.clips, names_);
    p->play(motion, at, fade);
}

void GltfLoader::updateInstance(std::size_t index, double now) {
    if (!std::isfinite(now)) return;
    if (const auto it = playback_.find(index); it != playback_.end()) it->second->update(now);
}

bool GltfLoader::setInstanceNodeTransform(std::size_t index, const std::string& name,
                                          const std::string& parent,
                                          const filament::math::mat4f& local, bool relative) {
    if (index >= instances_.size() || !names_ || name.empty()) return false;
    auto& tcm = engine_.getTransformManager();
    auto nameOf = [&](utils::Entity e) -> const char* {
        const auto ni = names_->getInstance(e);
        return ni ? names_->getName(ni) : nullptr;
    };
    auto it = nodeNames_.find(index);
    if (it == nodeNames_.end()) {
        // 実体の木を深さ優先でたどって「名前 → ノード」を作る（同じ名前はたどった順 =
        // MSFT の「深さ優先で最初に合うノード」）。
        auto& table = nodeNames_[index];
        auto& rest = nodeRest_[index];
        std::vector<utils::Entity> stack{instances_[index]->getRoot()};
        while (!stack.empty()) {
            const utils::Entity e = stack.back();
            stack.pop_back();
            const auto ti = tcm.getInstance(e);
            if (const char* n = nameOf(e); n && *n) {
                table[n].push_back(e);
                if (ti) rest[e.getId()] = tcm.getTransform(ti);
            }
            if (!ti) continue;
            const std::size_t count = tcm.getChildCount(ti);
            std::vector<utils::Entity> kids(count);
            if (count > 0) tcm.getChildren(ti, kids.data(), count);
            for (std::size_t k = count; k-- > 0;) stack.push_back(kids[k]);  // 先の子から
        }
        it = nodeNames_.find(index);
    }
    const auto found = it->second.find(name);
    if (found == it->second.end()) return false;
    for (const utils::Entity e : found->second) {
        const auto ti = tcm.getInstance(e);
        if (!ti) continue;
        if (!parent.empty()) {
            const char* pn = nameOf(tcm.getParent(ti));
            if (!pn || parent != pn) continue;
        }
        if (relative) {
            const auto& rest = nodeRest_[index];
            const auto r = rest.find(e.getId());
            tcm.setTransform(ti, r != rest.end() ? r->second * local : local);
        } else {
            tcm.setTransform(ti, local);
        }
        return true;
    }
    return false;
}

namespace {

// 材質のパラメータ name の型（無い・サンプラーなら false）。Filament は型の合わない
// setParameter を前提条件の違反として止める（1.81 の gltfio の ubershader では
// emissiveFactor が float3。以前ここで float4 を入れていて、掴んだ glTF の物を光らせた
// 瞬間にプロセスごと終わった）。
bool parameterType(const filament::Material& m, const char* name,
                   filament::Material::ParameterType& out) {
    const std::size_t n = m.getParameterCount();
    std::vector<filament::Material::ParameterInfo> infos(n);
    m.getParameters(infos.data(), n);
    for (const auto& info : infos) {
        if (info.isSampler || info.isSubpass || std::strcmp(info.name, name) != 0) continue;
        out = info.type;
        return true;
    }
    return false;
}

// 色を float3 / float4 のどちらの欄にも入れる（型の違う欄・無い欄は触らない）。
void setColorParameter(filament::MaterialInstance& mi, const char* name,
                       const filament::math::float4& v) {
    using Type = filament::Material::ParameterType;
    Type type{};
    if (!parameterType(*mi.getMaterial(), name, type)) return;
    if (type == Type::FLOAT4) {
        mi.setParameter(name, v);
    } else if (type == Type::FLOAT3) {
        mi.setParameter(name, filament::math::float3{v.x, v.y, v.z});
    }
}

// setColorParameter の逆（欄が無い・型が違えば fallback）。
filament::math::float4 colorParameter(const filament::MaterialInstance& mi, const char* name,
                                      const filament::math::float4& fallback) {
    using Type = filament::Material::ParameterType;
    Type type{};
    if (!parameterType(*mi.getMaterial(), name, type)) return fallback;
    if (type == Type::FLOAT4) return mi.getParameter<filament::math::float4>(name);
    if (type == Type::FLOAT3) {
        return filament::math::float4{mi.getParameter<filament::math::float3>(name), 1.0f};
    }
    return fallback;
}

}  // namespace

void GltfLoader::setInstanceTint(std::size_t index,
                                 const filament::math::float3& color,
                                 float amount) {
    if (index >= instances_.size()) return;
    auto* inst = instances_[index];

    // baseColorFactor multiplies the model's colour/texture: pushing it above
    // 1 brightens without changing hue. The emissive term carries the actual
    // highlight colour and shows up regardless of lighting, so the grabbed
    // object reads clearly even in shadow.
    //
    // どちらもモデル自身の色（glTF の baseColorFactor / emissiveFactor）を基準にする。1 や 0 を
    // 直に入れると、テクスチャでなく係数で色を持つモデルが、選択を外した後も白いまま残る。
    const float brighten = 1.0f + amount * 0.5f;
    const filament::math::float3 emissive{color.x * amount * 0.8f,
                                          color.y * amount * 0.8f,
                                          color.z * amount * 0.8f};

    filament::MaterialInstance* const* mis = inst->getMaterialInstances();
    // 欄の有無と型（float3 / float4）は材質ごとに見る（ubershader の種類と Filament の版で
    // 違う。型が合わないと Filament が止める）。
    const std::size_t n = inst->getMaterialInstanceCount();
    auto& rest = restColors_[index];
    if (rest.size() != n) {
        rest.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            rest[i].base = colorParameter(*mis[i], "baseColorFactor", rest[i].base);
            rest[i].emissive = colorParameter(*mis[i], "emissiveFactor", rest[i].emissive);
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        const auto& r = rest[i];
        setColorParameter(*mis[i], "baseColorFactor",
                          {r.base.x * brighten, r.base.y * brighten, r.base.z * brighten, r.base.w});
        setColorParameter(*mis[i], "emissiveFactor",
                          {r.emissive.x + emissive.x, r.emissive.y + emissive.y,
                           r.emissive.z + emissive.z, r.emissive.w});
    }
}

#else  // no gltfio in this build

GltfLoader::GltfLoader(filament::Engine& engine, filament::Scene& scene)
    : engine_(engine), scene_(scene) {}

GltfLoader::~GltfLoader() = default;

std::size_t GltfLoader::loadModel(const std::string& path) {
    throw wizengine::AssetError(
        path, "this build has no glTF support (gltfio libraries were not found "
              "at configure time)");
}

std::size_t GltfLoader::loadModelFromMemory(const std::string& key, const std::uint8_t*,
                                            std::size_t) {
    throw wizengine::AssetError(
        key, "this build has no glTF support (gltfio libraries were not found "
             "at configure time)");
}

bool GltfLoader::setInstanceNodeTransform(std::size_t, const std::string&, const std::string&,
                                          const filament::math::mat4f&, bool) {
    return false;
}

float GltfLoader::modelSize(std::size_t) const { return 0.0f; }

std::size_t GltfLoader::createInstance(std::size_t, int, bool) { return kInvalid; }

void GltfLoader::releaseInstance(std::size_t) {}

int GltfLoader::clip(std::size_t, const std::string&) { return -1; }

bool GltfLoader::clipMovesMorphs(std::size_t, int) { return false; }

void GltfLoader::playInstance(std::size_t, const ClipMotion&, double, double) {}

void GltfLoader::updateInstance(std::size_t, double) {}

void GltfLoader::setInstanceTransform(std::size_t,
                                      const filament::math::mat4f&) {}

void GltfLoader::setInstanceTint(std::size_t,
                                 const filament::math::float3&, float) {}

#endif

}  // namespace wizengine
