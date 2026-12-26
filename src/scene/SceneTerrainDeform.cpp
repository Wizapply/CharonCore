// 掘れる地面（物理プラグインの約束 v34。PHYSICS スレッド）: <terrain deform="true"> の高さ格子を
// 掘れる地面を持つ物理へ渡し（startDeformableTerrain）、物理のパスの後に変わった高さを読み戻して
// 描画の格子を差し替える（pullDeformableTerrain）。持たない物理（Core）では呼ばれない
// = 今までどおり自前の接触の動かない地面。
// 張ったときの格子は deformBase_ に持ち、作り直し（Reset・物理の切り替え）ではそこから張り直す
// （掘られた後の格子から張り直さない）。
#include "scene/SceneInternal.h"
#include "fluid/FluidSeed.h"  // 粒の玉の形（particleMeshIndices / kParticleVerts）

using namespace scene_detail;

bool Scene::startDeformableTerrain(
    std::shared_ptr<const wizengine::terrain::HeightField> field) {
    namespace wt = wizengine::terrain;
    // 掘られた格子（自分で差し替えた物）なら張ったときの格子へ戻す。
    if (deformBase_ && field && field == deformLiveField_) {
        field = deformBase_;
        std::lock_guard<std::mutex> lk(objectsMutex_);
        std::lock_guard<std::mutex> fl(terrainFieldMutex_);
        terrainField_ = field;
        terrainMeshDirty_ = true;
    }
    deformLive_ = false;
    deformLiveField_.reset();
    deformTools_.clear();
    {
        // 前の粒は描かない（張り直し・Reset で消す）。
        std::lock_guard<std::mutex> lk(objectsMutex_);
        deformParticles_.clear();
        deformParticlesDirty_ = true;
    }
    if (!field || !field->valid()) return false;
    BodyTransform pose;
    copyTerrainFieldAndPose(pose);
    DeformableTerrainSpec spec;
    spec.position = chronoPos(pose);
    spec.rotation = toChrono(pose);
    const int n = field->verticesPerSide();
    spec.countX = spec.countZ = n;
    spec.minX = field->minX();
    spec.minZ = field->minZ();
    spec.cell = field->cellSize();
    spec.heights.resize(std::size_t(n) * std::size_t(n));
    const auto& s = field->samples();
    for (std::size_t k = 0; k < spec.heights.size() && k < s.size(); ++k) {
        spec.heights[k] = double(field->baseY()) + double(s[k]);
    }
    spec.maxDepth = terrain_.depth;
    spec.soil = terrain_.soil;
    if (!physics_.setDeformableTerrain(spec)) {
        LOGW("scene", "terrain: the %s backend refused the deformable terrain - "
                      "using the static terrain", physics_.backendName());
        return false;
    }
    deformBase_ = field;
    deformLive_ = true;
    for (const auto& d : terrain_.diggers) {
        std::size_t phys = PhysicsWorld::kInvalidId;
        for (const auto& obj : boxes_) {
            if (obj.alive && obj.desc.name == d.body) phys = obj.physId;
        }
        if (phys == PhysicsWorld::kInvalidId) {
            LOGW("scene", "terrain: digger body \"%s\" not found - ignored", d.body.c_str());
            continue;
        }
        const auto v = [](const wizengine::Vec3d& a) { return chrono::ChVector3d(a.x, a.y, a.z); };
        DiggingToolSpec tool{v(d.cutA), v(d.cutB), v(d.topA), v(d.topB), v(d.direction), d.options};
        if (!physics_.setDiggingTool(phys, tool)) {
            LOGW("scene", "terrain: digger body \"%s\" was refused by the backend",
                 d.body.c_str());
            continue;
        }
        deformTools_.emplace_back(d.body, phys);
    }
    LOGI("scene", "terrain: deformable terrain %dx%d points (cell %.3f m) on the %s backend, "
                  "%zu digger(s)", n, n, double(spec.cell), physics_.backendName(),
         deformTools_.size());
    return true;
}

void Scene::pullDeformableTerrain() {
    if (!deformLive_ || !deformBase_) return;
    const int n = deformBase_->verticesPerSide();
    const std::size_t count = std::size_t(n) * std::size_t(n);
    std::vector<double> solid(count, 0.0), shown(count, 0.0);
    if (physics_.terrainHeights(solid, false) != count) return;
    if (physics_.terrainHeights(shown, true) != count) shown = solid;
    std::vector<DeformToolStat> stats;
    for (const auto& t : deformTools_) {
        DeformToolStat st;
        st.body = t.first;
        if (physics_.diggingToolState(t.second, st.stats)) stats.push_back(st);
    }
    // 離れた粒（v55）。描く数には上限を置く（1 粒 = 6 頂点）。
    constexpr std::size_t kMaxDrawnParticles = 200000;
    std::vector<double> loose;
    const std::size_t looseTotal = physics_.looseParticles(loose, kMaxDrawnParticles);
    std::vector<float> particles(loose.begin(), loose.end());
    // 描画の格子（動く土を含めた高さ）。変わっていなければ差し替えない。
    std::shared_ptr<const wizengine::terrain::HeightField> cur = terrainField();
    bool changed = !cur || cur->verticesPerSide() != n;
    if (!changed) {
        const auto& s = cur->samples();
        const double base = double(cur->baseY());
        for (std::size_t k = 0; k < count && !changed; ++k) {
            changed = std::abs(double(s[k]) + base - shown[k]) > 1e-5;
        }
    }
    std::shared_ptr<wizengine::terrain::HeightField> next;
    if (changed) {
        next = std::make_shared<wizengine::terrain::HeightField>(*deformBase_);
        auto& s = next->samples();
        const double base = double(next->baseY());
        for (std::size_t k = 0; k < count && k < s.size(); ++k) s[k] = float(shown[k] - base);
    }
    std::lock_guard<std::mutex> lk(objectsMutex_);
    if (!particles.empty() || !deformParticles_.empty()) {
        deformParticles_.swap(particles);
        deformParticlesDirty_ = true;
    }
    std::lock_guard<std::mutex> fl(terrainFieldMutex_);
    deformParticleTotal_ = looseTotal;
    deformHeights_.swap(solid);
    deformStats_.swap(stats);
    deformTime_ = simClock_;
    if (next) {
        terrainField_ = next;
        deformLiveField_ = next;
        const int c = next->chunksPerSide(kTerrainChunkQuads);
        terrainChunkDirty_ = terrainChunkDirty_.united(wizengine::terrain::GridRect{0, 0, c, c});
    }
}

nlohmann::json Scene::deformTerrainJson() const {
    std::lock_guard<std::mutex> fl(terrainFieldMutex_);
    nlohmann::json j;
    if (!deformLive_ || !deformBase_) return j;
    const auto v = [](const chrono::ChVector3d& a) { return nlohmann::json{a.x(), a.y(), a.z()}; };
    j["count"] = deformBase_->verticesPerSide();
    j["minX"] = deformBase_->minX();
    j["minZ"] = deformBase_->minZ();
    j["cell"] = deformBase_->cellSize();
    j["simTime"] = deformTime_;
    j["heights"] = deformHeights_;  // 動く土を含めない地面の高さ（地面のフレーム、行優先 j * count + i）
    nlohmann::json tools = nlohmann::json::array();
    double looseMass = 0.0;
    std::size_t looseCount = 0;
    for (const auto& t : deformStats_) {
        tools.push_back({{"body", t.body},
                         {"separation", v(t.stats.separationForce)},
                         {"deformation", v(t.stats.deformationForce)},
                         {"contact", v(t.stats.contactForce)},
                         {"soilMass", t.stats.soilMass}});
        looseMass = t.stats.looseMass;
        looseCount = t.stats.looseCount;
    }
    j["tools"] = tools;
    j["looseMass"] = looseMass;
    j["looseCount"] = looseCount;
    j["particles"] = deformParticleTotal_;  // 地面から離れた粒の数（v55。持たない物理は 0）
    return j;
}

void Scene::drawLooseParticles(const std::vector<float>& xyzr) {
    namespace fl = wizengine::fluid;
    constexpr std::size_t kNoShape = static_cast<std::size_t>(-1);
    const std::size_t count = xyzr.size() / 4;
    // 数が変われば作り直す（流体の玉と同じ描き方: 1 粒 = 正八面体）。
    if (count != deformParticleShapeCount_ && deformParticleShape_ != kNoShape) {
        renderer_.removeShape(deformParticleShape_);
        deformParticleShape_ = kNoShape;
        deformParticleShapeCount_ = 0;
    }
    if (count == 0) return;
    if (deformParticleShape_ == kNoShape) {
        const std::vector<unsigned> idx = fl::particleMeshIndices(count);
        deformParticleShape_ = renderer_.addSoftShape(
            count * fl::kParticleVerts, std::vector<uint32_t>(idx.begin(), idx.end()));
        deformParticleShapeCount_ = count;
        renderer_.setShapeColor(deformParticleShape_, {0.42f, 0.33f, 0.24f});
        wizengine::ShapeMaterial m;
        m.roughness = 0.9f;
        m.reflectance = 0.3f;
        renderer_.setShapeMaterial(deformParticleShape_, m);
    }
    // 粒ごとの半径で頂点を置く（particleMeshVertices は半径 1 つなので、向きだけ借りる）。
    static const float kDir[fl::kParticleVerts][3] = {
        {1, 0, 0}, {0, 1, 0}, {-1, 0, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
    };
    deformParticlePos_.resize(count * fl::kParticleVerts * 3);
    deformParticleNrm_.resize(count * fl::kParticleVerts * 3);
    std::size_t o = 0;
    for (std::size_t p = 0; p < count; ++p) {
        const float* q = &xyzr[p * 4];
        for (const auto& d : kDir) {
            for (int a = 0; a < 3; ++a) {
                deformParticlePos_[o + a] = q[a] + d[a] * q[3];
                deformParticleNrm_[o + a] = d[a];
            }
            o += 3;
        }
    }
    renderer_.setSoftShapeVertices(deformParticleShape_, deformParticlePos_.data(),
                                   deformParticleNrm_.data(), count * fl::kParticleVerts);
}
