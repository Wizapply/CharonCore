// 流体: 水面（<water>）と流体粒子（<fluid>）の Scene 側の受け持ち。
//   ・流体粒子の実体を作る（buildFluid。シミュレート開始と、その最中の系の作り直し）
//   ・ブラウザの edit.water / edit.fluid（部分更新）
//   ・/scene の water / fluid / fluidStatus
// 水面の浮力・抗力と、水面・粒子の描画は FluidComponent の担当（ここは設計値と
// Chrono の流体コンテナまで）。

#include "scene/SceneInternal.h"

#include "fluid/FluidSeed.h"

namespace {

// 文書の箱 → 純粋な計算の箱。
std::vector<wizengine::fluid::FluidBlock> toBlocks(const ed::FluidDesc& f) {
    std::vector<wizengine::fluid::FluidBlock> out;
    out.reserve(f.blocks.size());
    for (const auto& b : f.blocks) {
        wizengine::fluid::FluidBlock fb;
        fb.center = {b.position.x, b.position.y, b.position.z};
        fb.half = {b.half.x, b.half.y, b.half.z};
        fb.velocity = {b.velocity.x, b.velocity.y, b.velocity.z};
        out.push_back(fb);
    }
    return out;
}

}  // namespace

void Scene::buildFluid() {
    FluidStatus st;
    fluidLive_ = false;
    fluidBuiltVersion_ = editor_.fluidVersion();
    if (editor_.hasFluid()) {
        const ed::FluidDesc f = editor_.fluid();
        if (!f.enabled) {
            st.error = "fluid is disabled (enabled=\"false\")";
        } else if (f.blocks.empty()) {
            st.error = "no <block> in <fluid>";
        } else if (physics_.hasFluid()) {
            // enterMode が先に系を作り直すので、ここへは来ないはず（二重に足さない）。
            st.error = "the system already has fluid particles";
        } else {
            const wizengine::fluid::FluidSeedResult seed =
                wizengine::fluid::seedFluid(toBlocks(f), f.spacing, std::size_t(f.maxParticles));
            st.requested = seed.requested;
            st.truncated = seed.truncated;
            const ed::SimSettings sim = editor_.sim();
            const double dt = 1.0 / (double(std::max(1, sim.hz)) * double(std::max(1, sim.substeps)));
            FluidSpec spec;
            spec.positions = seed.positions;
            spec.velocities = seed.velocities;
            spec.kernelRadius = wizengine::fluid::kernelRadius(f.spacing);
            spec.particleMass = f.density * wizengine::fluid::particleVolume(f.spacing);
            spec.density = f.density;
            spec.viscosity = f.viscosity;
            spec.artificialPressure = f.pressure;
            spec.friction = f.friction;
            spec.cohesion = f.cohesion;
            spec.maxVelocity = f.maxSpeed;
            spec.recovery = f.recovery;
            spec.tau = f.relaxation * dt;
            spec.epsilon = f.epsilon;
            std::string why;
            if (physics_.addFluid(spec, why)) {
                st.particles = physics_.fluidParticleCount();
                fluidLive_ = true;
                if (seed.truncated) {
                    LOGW("scene", "fluid: %zu particles requested, capped at max=%d",
                         seed.requested, f.maxParticles);
                }
                // 粒子の流体は細かい刻みが要る（Chrono のデモは 1 ms）。粗い刻みは
                // 圧縮されたまま弾ける・剛体を抜ける、の元。
                if (dt > 0.0025) {
                    LOGW("scene", "fluid: the physics step is %.2f ms - fluid particles "
                                  "usually need <= 2 ms (raise <option rate> or substeps)",
                         dt * 1000.0);
                }
            } else {
                st.error = why;
                LOGW("scene", "fluid particles not created: %s", why.c_str());
                editor_.setStatus("流体粒子を作れませんでした: " + why);
            }
        }
    }
    std::lock_guard<std::mutex> lk(poseMutex_);
    fluidStatus_ = st;
}

bool Scene::resetFluid() {
    if (editor_.mode() != ed::AppMode::Simulate) return false;
    bool want = false;
    if (editor_.hasFluid()) {
        const ed::FluidDesc f = editor_.fluid();
        want = f.enabled && !f.blocks.empty();
    }
    const bool changed = editor_.fluidVersion() != fluidBuiltVersion_;
    // いつもの Reset: 作ったときのままなら、粒子をその場で書き戻すだけ。
    if (fluidLive_ && !changed) {
        physics_.resetFluid();
        return false;
    }
    if (!want && !fluidLive_ && !physics_.hasFluid()) return false;  // 流体と無関係
    // シミュレート中に足した / 外した / 設定を変えた: 開始と同じく系ごと作り直す
    // （粒子は外せない = FluidParticles.h。作り直しは置き直し・ジョイント・ケーブル・
    // 流体・snapshot まで済ませる）。系の種類が変わるなら syncBackend がそれをやる。
    if (!syncBackend()) rebuildPhysicsWorld(physics_.backend(), physics_.contactMethod());
    return true;
}

void Scene::applyWaterOp(const nlohmann::json& a) {
    // "present": false = 水面の節ごと外す。それ以外は送られてきたキーだけ上書きし、
    // 無かった水面は既定値から作る（アセットパネルの Water タイル）。
    if (a.contains("present") && a["present"].is_boolean() && !a["present"].get<bool>()) {
        editor_.setWater(false, editor_.water());
        // 消えた水面を選んだままにしない（Inspector に欄だけ残る）。
        if (editor_.selKind() == EditorState::SelKind::Water) editor_.clearSel();
        editor_.setStatus("水面を削除しました（アセットパネルの Water で戻せます）");
        return;
    }
    const bool had = editor_.hasWater();
    ed::WaterDesc base = had ? editor_.water() : ed::WaterDesc{};
    // 新しく置く水面は地面（y = 0）から少し上げる（同じ高さだと面が重なってちらつく）。
    if (!had && !a.contains("pos")) base.position.y = 0.5;
    editor_.setWater(true, ed::clampWater(ed::waterFromJson(a, base)));
    // 置いた水面はそのまま選択にする（地面・テレインの追加と同じ）。
    if (!had) selectSceneItem(EditorState::SelKind::Water);
    editor_.setStatus(had ? "水面を更新" : "水面を追加しました");
}

void Scene::applyFluidOp(const nlohmann::json& a) {
    const bool simulating = editor_.mode() == ed::AppMode::Simulate;
    const std::string later = simulating ? "（Reset か次のシミュレート開始で作り直します）" : "";
    if (a.contains("present") && a["present"].is_boolean() && !a["present"].get<bool>()) {
        editor_.setFluid(false, editor_.fluid());
        if (editor_.selKind() == EditorState::SelKind::Fluid) editor_.clearSel();
        editor_.setStatus("流体粒子を削除しました" +
                          std::string(simulating ? "（Reset か次のシミュレート開始で消えます）"
                                                 : "（アセットパネルの Fluid で戻せます）"));
        syncBackend();
        return;
    }
    const bool had = editor_.hasFluid();
    ed::FluidDesc base = had ? editor_.fluid() : ed::FluidDesc{};
    // 水の箱を足す / 消す（Inspector の箱の一覧）。足した箱・消した後の箱を選択にする。
    // 足す箱は元の箱（from、無ければ最後の箱）の写しを +X へ並べる（重ならない幅 + 少し）。
    if (had && a.contains("addBlock")) {
        if (base.blocks.size() >= ed::kMaxFluidBlocks) {
            editor_.setStatus("水の箱はこれ以上足せません（" +
                              std::to_string(ed::kMaxFluidBlocks) + " 個まで）");
            return;
        }
        ed::FluidBlockDesc b;
        const int from = ed::jsonInt(a, "from", int(base.blocks.size()) - 1);
        if (from >= 0 && std::size_t(from) < base.blocks.size()) {
            b = base.blocks[std::size_t(from)];
            b.position.x += b.half.x * 2.0 + 0.1;
        }
        base.blocks.push_back(b);
        editor_.setFluid(true, base);
        setEditorSel(editorCamera(), EditorState::SelKind::Fluid, 0,
                     int(editor_.fluid().blocks.size()) - 1);
        editor_.setStatus("水の箱を足しました" + later);
        return;
    }
    if (had && a.contains("removeBlock")) {
        const int i = ed::jsonInt(a, "removeBlock", -1);
        if (i < 0 || std::size_t(i) >= base.blocks.size()) return;
        base.blocks.erase(base.blocks.begin() + i);
        editor_.setFluid(true, base);
        const EditorState::Selection sel = editor_.selection();
        if (sel.kind == EditorState::SelKind::Fluid && sel.sub >= 0) {
            // 消した箱を選んでいたら流体全体へ、後ろの箱なら番号を詰める。
            const int sub = sel.sub == i ? -1 : (sel.sub > i ? sel.sub - 1 : sel.sub);
            editor_.setSel(EditorState::SelKind::Fluid, 0, sub);
        }
        editor_.setStatus("水の箱を削除しました" + later);
        return;
    }
    if (!had && base.blocks.empty() && !a.contains("blocks")) {
        // 新しく足すときは箱を 1 つ置いておく（空の流体は何も作らない）。
        base.blocks.push_back(ed::FluidBlockDesc{});
    }
    editor_.setFluid(true, ed::clampFluid(ed::fluidFromJson(a, base)));
    // 箱の数が減ったら、範囲の外の箱を選んだままにしない。
    const EditorState::Selection sel = editor_.selection();
    if (sel.kind == EditorState::SelKind::Fluid && sel.sub >= 0 &&
        std::size_t(sel.sub) >= editor_.fluid().blocks.size()) {
        editor_.setSel(EditorState::SelKind::Fluid, 0, -1);
    }
    if (!had) selectSceneItem(EditorState::SelKind::Fluid);
    // 流体があれば Multicore を選ぶ（無くなれば既定へ戻す）。
    syncBackend();
    editor_.setStatus(std::string(had ? "流体粒子を更新" : "流体粒子を追加しました") + later);
}

// ---- ギズモ（PHYSICS thread）--------------------------------------------------------
// 設計値を書くだけ（流体粒子の実体はシミュレート開始で作る）。ドラッグの間は毎フレーム
// 来るので、ステータスは出さず、値が変わらなければ版を進めない。

void Scene::moveWater(double x, double y, double z) {
    if (!editor_.hasWater()) return;
    ed::WaterDesc w = editor_.water();
    if (w.position.x == x && w.position.y == y && w.position.z == z) return;
    w.position = {x, y, z};
    editor_.setWater(true, w);
}

void Scene::resizeWater(double sizeX, double sizeZ) {
    if (!editor_.hasWater()) return;
    ed::WaterDesc w = editor_.water();
    const double hx = sizeX * 0.5, hz = sizeZ * 0.5;
    if (w.halfX == hx && w.halfZ == hz) return;
    w.halfX = hx;
    w.halfZ = hz;
    editor_.setWater(true, w);
}

void Scene::moveFluidBlock(int block, double x, double y, double z) {
    if (!editor_.hasFluid()) return;
    ed::FluidDesc f = editor_.fluid();
    if (block < 0 || std::size_t(block) >= f.blocks.size()) return;
    auto& p = f.blocks[std::size_t(block)].position;
    if (p.x == x && p.y == y && p.z == z) return;
    p = {x, y, z};
    editor_.setFluid(true, f);
}

void Scene::resizeFluidBlock(int block, double sx, double sy, double sz) {
    if (!editor_.hasFluid()) return;
    ed::FluidDesc f = editor_.fluid();
    if (block < 0 || std::size_t(block) >= f.blocks.size()) return;
    auto& h = f.blocks[std::size_t(block)].half;
    const ed::Vec3d nh{sx * 0.5, sy * 0.5, sz * 0.5};
    if (h.x == nh.x && h.y == nh.y && h.z == nh.z) return;
    h = nh;
    editor_.setFluid(true, f);
}

void Scene::moveFluid(double x, double y, double z) {
    if (!editor_.hasFluid()) return;
    ed::FluidDesc f = editor_.fluid();
    if (f.blocks.empty()) return;
    const ed::Vec3d c = ed::fluidCenter(f);
    const double dx = x - c.x, dy = y - c.y, dz = z - c.z;
    if (dx == 0.0 && dy == 0.0 && dz == 0.0) return;
    for (auto& b : f.blocks) {
        b.position.x += dx;
        b.position.y += dy;
        b.position.z += dz;
    }
    editor_.setFluid(true, f);
}

nlohmann::json Scene::fluidJson() {
    nlohmann::json j;
    j["water"] = editor_.hasWater() ? ed::toJson(editor_.water()) : nlohmann::json();
    j["fluid"] = editor_.hasFluid() ? ed::toJson(editor_.fluid()) : nlohmann::json();
    FluidStatus st;
    {
        std::lock_guard<std::mutex> lk(poseMutex_);
        st = fluidStatus_;
    }
    j["fluidStatus"] = {{"particles", st.particles},
                        {"requested", st.requested},
                        {"truncated", st.truncated},
                        {"error", st.error}};
    return j;
}

// ---- 空気 ---------------------------------------------------------------------------

namespace {
// 文書の値 → 純粋な計算の語彙（fluid/ は文書を知らない）。
wizengine::fluid::AirSettings airSettingsOf(const ed::SimSettings& s) {
    wizengine::fluid::AirSettings a;
    a.density = s.airDensity;
    a.atmosphere = s.airAtmosphere;
    a.temperature = s.airTemperature;
    a.humidity = s.airHumidity;
    a.pressure = s.airPressure;
    a.altitude = s.airAltitude;
    a.wind = {s.windX, s.windY, s.windZ};
    a.drag = s.airDrag;
    a.lift = s.airLift;
    a.magnus = s.airMagnus;
    return a;
}
}  // namespace

wizengine::fluid::AirState Scene::airNow() {
    const wizengine::fluid::AirSettings doc = airSettingsOf(editor_.sim());
    wizengine::fluid::AirOverride ov;
    const bool simulating = editor_.mode() == ed::AppMode::Simulate;
    const std::uint64_t gen = runGeneration();
    {
        std::lock_guard<std::mutex> lk(airMutex_);
        if (simulating && airOverrideGeneration_ == gen) ov = airOverride_;
    }
    return wizengine::fluid::resolveAir(doc, ov);
}

void Scene::setAirOverride(const wizengine::fluid::AirOverride& ov) {
    const std::uint64_t gen = runGeneration();
    std::lock_guard<std::mutex> lk(airMutex_);
    airOverride_ = ov;
    airOverrideGeneration_ = gen;
}

nlohmann::json Scene::airJson() {
    const wizengine::fluid::AirState a = airNow();
    return nlohmann::json{{"density", a.density},
                          {"fromConditions", a.fromConditions},
                          {"conditionsDensity", a.conditionsDensity},
                          {"temperature", a.temperature},
                          {"humidity", a.humidity},
                          {"pressure", a.pressure},
                          {"altitude", a.altitude},
                          {"localPressure", a.localPressure},
                          {"wind", {{"x", a.wind.x}, {"y", a.wind.y}, {"z", a.wind.z}}},
                          {"drag", a.drag},
                          {"lift", a.lift},
                          {"magnus", a.magnus},
                          {"scripted", a.scripted}};
}
