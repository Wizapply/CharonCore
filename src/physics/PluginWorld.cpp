// 外部物理プラグインの読み込みと詰め替え。説明は PluginWorld.h と PhysicsPlugin.h。

#include "physics/PluginWorld.h"

#include "core/Log.h"
#include "physics/PhysicsPlugin.h"

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace wizengine {
namespace physics {

namespace {

namespace pl = plugin;

std::mutex gMutex;
std::string gPath;
bool gLoadTried = false;
pl::CreateFn gCreate = nullptr;
std::string gLoadError;

std::filesystem::path exeDir() {
#if defined(_WIN32)
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

// DLL を読んで生成関数を引く（1 回だけ。gMutex の下で呼ぶ）。
pl::CreateFn loadLocked(std::string& why) {
    if (gLoadTried) {
        why = gLoadError;
        return gCreate;
    }
    gLoadTried = true;
    if (gPath.empty()) {
        gLoadError = "physics.plugin is not set in config.json";
        why = gLoadError;
        return nullptr;
    }
    std::filesystem::path p = std::filesystem::u8path(gPath);
    if (p.is_relative()) p = exeDir() / p;
#if defined(_WIN32)
    // プラグインのフォルダを先に探し、その後は通常の順（PATH を含む）で依存 DLL を探す。
    HMODULE mod = LoadLibraryExW(p.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!mod) {
        gLoadError = "cannot load physics plugin " + p.u8string() + " (Windows error " +
                     std::to_string(GetLastError()) + ")";
        why = gLoadError;
        return nullptr;
    }
    gCreate = reinterpret_cast<pl::CreateFn>(GetProcAddress(mod, pl::kCreateSymbol));
#else
    void* mod = dlopen(p.u8string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!mod) {
        gLoadError = "cannot load physics plugin " + p.u8string() + ": " + dlerror();
        why = gLoadError;
        return nullptr;
    }
    gCreate = reinterpret_cast<pl::CreateFn>(dlsym(mod, pl::kCreateSymbol));
#endif
    if (!gCreate) {
        gLoadError = "physics plugin " + p.u8string() + " has no " + pl::kCreateSymbol;
        why = gLoadError;
        return nullptr;
    }
    LOGI("physics", "physics plugin loaded: %s", p.u8string().c_str());
    return gCreate;
}

pl::Vec3 toPl(const chrono::ChVector3d& v) { return pl::Vec3{v.x(), v.y(), v.z()}; }
pl::Quat toPl(const chrono::ChQuaternion<>& q) { return pl::Quat{q.e0(), q.e1(), q.e2(), q.e3()}; }
pl::Pose toPl(const chrono::ChVector3d& p, const chrono::ChQuaternion<>& q) {
    return pl::Pose{toPl(p), toPl(q)};
}
chrono::ChVector3d toCh(const pl::Vec3& v) { return chrono::ChVector3d(v.x, v.y, v.z); }

std::vector<pl::Shape> toPl(const std::vector<ExtraShape>& extras) {
    std::vector<pl::Shape> out;
    out.reserve(extras.size());
    for (const ExtraShape& e : extras) {
        pl::Shape s;
        s.kind = e.sphere ? pl::ShapeKind::Sphere
                          : e.cylinder ? pl::ShapeKind::Cylinder : pl::ShapeKind::Box;
        s.size = toPl(e.size);
        s.local = toPl(e.pos, e.rot);
        out.push_back(s);
    }
    return out;
}

// BodyOptions の摩擦モデルの欄を約束の形へ（番号は FrictionModelKind / FrictionSolve と同じ）。
pl::FrictionModel frictionModelOf(const BodyOptions& o) {
    pl::FrictionModel m;
    m.kind = static_cast<pl::FrictionModelKind>(std::clamp(o.frictionModel, 0, 3));
    m.solve = static_cast<pl::FrictionSolve>(std::clamp(o.frictionSolve, 0, 3));
    m.normalForce = o.frictionNormal > 0.0f ? double(o.frictionNormal) : -1.0;
    m.primaryDir = pl::Vec3{o.frictionDir.x(), o.frictionDir.y(), o.frictionDir.z()};
    m.secondaryFriction = o.friction2 >= 0.0f ? double(o.friction2) : -1.0;
    m.slipViscosity = o.slipVisc >= 0.0f ? double(o.slipVisc) : -1.0;
    m.slipViscosity2 = o.slipVisc2 >= 0.0f ? double(o.slipVisc2) : -1.0;
    return m;
}

// 向きで違う摩擦を持たないプラグインに、文書がそれを使うことを 1 度だけ知らせる。
void warnUnsupportedAnisotropic(pl::World& w, const BodyOptions& o) {
    static bool warned = false;
    if (warned || !o.hasAnisotropicFriction()) return;
    if (w.supports(pl::Feature::AnisotropicFriction)) return;
    warned = true;
    LOGW("physics", "friction2 / slipvisc / slipvisc2 are not supported by this physics plugin - ignored");
}

// 円錐 + friction2（v53）を箱へ倒すプラグインに、そのことを 1 度だけ知らせる。
void warnNoCohesion(pl::World& w, const BodyOptions& o) {
    static bool warned = false;
    if (warned || !(o.cohesion > 0.0f) || w.supports(pl::Feature::Cohesion)) return;
    warned = true;
    LOGW("physics", "cohesion is not supported by this physics plugin - ignored");
}

void warnConeAsBox(pl::World& w, const BodyOptions& o) {
    static bool warned = false;
    if (warned || o.frictionModel != int(pl::FrictionModelKind::Cone) || o.friction2 < 0.0f) return;
    if (!w.supports(pl::Feature::AnisotropicFriction) || w.supports(pl::Feature::AnisotropicCone)) return;
    warned = true;
    LOGW("physics", "frictionmodel cone with friction2 is solved as a box by this physics plugin");
}

}  // namespace

void setPhysicsPluginPath(const std::string& path) {
    std::lock_guard<std::mutex> lk(gMutex);
    gPath = path;
}

bool physicsPluginAvailable() {
    std::lock_guard<std::mutex> lk(gMutex);
    std::string why;
    return loadLocked(why) != nullptr;
}

std::unique_ptr<PluginWorld> PluginWorld::create(std::string& why) {
    pl::CreateFn create = nullptr;
    {
        std::lock_guard<std::mutex> lk(gMutex);
        create = loadLocked(why);
    }
    if (!create) return nullptr;
    char error[512] = {};
    // 終端の 1 バイトは渡さない（プラグインが埋め切っても文字列として読める）。
    pl::World* w = create(pl::kApiVersion, error, sizeof(error) - 1);
    if (!w) {
        why = std::string("physics plugin refused to start: ") + error;
        return nullptr;
    }
    return std::unique_ptr<PluginWorld>(new PluginWorld(w));
}

PluginWorld::PluginWorld(pl::World* world) : w_(world) {}

PluginWorld::~PluginWorld() {
    if (w_) w_->destroy();
}

const char* PluginWorld::name() const {
    const char* n = w_->name();
    return n ? n : "plugin";  // %s や std::string へそのまま渡されるので null を返さない
}

void PluginWorld::step(double dt) {
    if (dt > 0.0) w_->step(dt);
}

StepTimers PluginWorld::timers() const {
    StepTimers t;
    t.step = w_->lastStepMs();
    return t;
}

void PluginWorld::setGravity(double gx, double gy, double gz) {
    w_->setGravity(pl::Vec3{gx, gy, gz});
}

void PluginWorld::setGravityField(int kind, double cx, double cy, double cz, double strength) {
    pl::GravityField f;
    f.kind = kind == 1   ? pl::GravityFieldKind::Point
             : kind == 2 ? pl::GravityFieldKind::Linear
                         : pl::GravityFieldKind::Uniform;
    f.center = pl::Vec3{cx, cy, cz};
    f.strength = strength;
    w_->setGravityField(f);
}
void PluginWorld::setNumThreads(int threads) { w_->setNumThreads(threads); }
void PluginWorld::setSurfaceMaterial(float friction, float restitution) {
    w_->setSurfaceMaterial(friction, restitution);
}
void PluginWorld::setRollingFriction(float rolling, float spinning) {
    w_->setRollingFriction(rolling, spinning);
}

void PluginWorld::setSurfacePath(std::size_t id, const BodyOptions& options) {
    std::vector<pl::Vec3> pts;
    pts.reserve(options.surfacePath.size());
    for (const auto& p : options.surfacePath) pts.push_back(pl::Vec3{p.x(), p.y(), p.z()});
    w_->setBodySurfacePath(id, pts.empty() ? nullptr : pts.data(), pts.size(),
                           options.surfacePathSpeed);
}

void PluginWorld::setSurfaceSpin(std::size_t id, const BodyOptions& options) {
    const auto& w = options.surfaceSpin;
    const auto& c = options.surfaceSpinCenter;
    w_->setBodySurfaceSpin(id, pl::Vec3{w.x(), w.y(), w.z()}, pl::Vec3{c.x(), c.y(), c.z()},
                           options.surfaceSpinRadius);
}

void PluginWorld::setBodySurface(std::size_t id, const BodyOptions& options) {
    if (id == kInvalidId) return;
    w_->setBodySurface(id, options.friction, options.restitution, options.rolling);
    const auto& v = options.surfaceVelocity;
    w_->setBodySurfaceVelocity(id, pl::Vec3{v.x(), v.y(), v.z()});
    setSurfacePath(id, options);  // v28。2 点未満 = 外す
    setSurfaceSpin(id, options);  // v31。零 = 外す
    w_->setBodyContactStiffness(id, options.young);  // v11。負 = 既定に戻す
    warnUnsupportedAnisotropic(*w_, options);
    warnConeAsBox(*w_, options);
    w_->setBodyFrictionModel(id, frictionModelOf(options));  // v23。既定 = 元に戻す
    w_->setBodyContactReduction(id, std::max(0, options.contactReduce));  // v24。0 = 元に戻す
    warnNoCohesion(*w_, options);
    w_->setBodyCohesion(id, std::max(0.0f, options.cohesion), std::max(0.0f, options.cohesionDist));  // v56
}

void PluginWorld::setSurfaceCombine(int mode) { w_->setSurfaceCombine(mode); }
void PluginWorld::setDamping(double linearPerSecond, double angularPerSecond) {
    w_->setDamping(linearPerSecond, angularPerSecond);
}

std::size_t PluginWorld::addBox(double sx, double sy, double sz, double density,
                                const chrono::ChVector3d& pos, const chrono::ChQuaternion<>& rot,
                                bool fixed, const std::vector<ExtraShape>& extras) {
    const auto ex = toPl(extras);
    const std::size_t id = w_->addBox(pl::Vec3{sx, sy, sz}, density, toPl(pos, rot), fixed,
                                      ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::addSphere(double radius, double density, const chrono::ChVector3d& pos,
                                   const chrono::ChQuaternion<>& rot, bool fixed,
                                   const std::vector<ExtraShape>& extras) {
    const auto ex = toPl(extras);
    const std::size_t id =
        w_->addSphere(radius, density, toPl(pos, rot), fixed, ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::addFrame(double mass, const chrono::ChVector3d& pos,
                                  const chrono::ChQuaternion<>& rot, bool fixed,
                                  const std::vector<ExtraShape>& extras) {
    const auto ex = toPl(extras);
    const std::size_t id = w_->addFrame(mass, toPl(pos, rot), fixed, ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::addConvexHull(const std::vector<chrono::ChVector3d>& points, double mass,
                                       const chrono::ChVector3d& pos,
                                       const chrono::ChQuaternion<>& rot,
                                       const std::vector<ExtraShape>& extras,
                                       chrono::ChVector3d* hullCenter) {
    if (hullCenter) *hullCenter = chrono::ChVector3d(0, 0, 0);
    std::vector<pl::Vec3> pts;
    pts.reserve(points.size());
    for (const auto& p : points) pts.push_back(toPl(p));
    const auto ex = toPl(extras);
    const std::size_t id = w_->addConvexHull(pts.data(), pts.size(), mass, toPl(pos, rot),
                                             ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::addConvexParts(const std::vector<std::vector<chrono::ChVector3d>>& parts,
                                        double mass, const chrono::ChVector3d& pos,
                                        const chrono::ChQuaternion<>& rot,
                                        const std::vector<ExtraShape>& extras,
                                        chrono::ChVector3d* hullCenter) {
    if (hullCenter) *hullCenter = chrono::ChVector3d(0, 0, 0);
    std::vector<pl::Vec3> pts;
    std::vector<std::size_t> sizes;
    for (const auto& part : parts) {
        if (part.size() < 4) continue;  // 凸包にならない部品は渡さない
        for (const auto& p : part) pts.push_back(toPl(p));
        sizes.push_back(part.size());
    }
    if (sizes.empty()) return kInvalidId;
    const auto ex = toPl(extras);
    const std::size_t id = w_->addConvexParts(pts.data(), pts.size(), sizes.data(), sizes.size(),
                                              mass, toPl(pos, rot), ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::addTriangleMesh(const std::vector<chrono::ChVector3d>& vertices,
                                         const std::vector<std::array<int, 3>>& triangles,
                                         double mass, const chrono::ChVector3d& pos,
                                         const chrono::ChQuaternion<>& rot, bool fixed,
                                         const std::vector<ExtraShape>& extras) {
    if (vertices.empty() || triangles.empty()) return kInvalidId;
    std::vector<pl::Vec3> pts;
    pts.reserve(vertices.size());
    for (const auto& p : vertices) pts.push_back(toPl(p));
    // 範囲外の添字の三角形は捨てる（組み込みの物理と同じ）。
    std::vector<int> idx;
    idx.reserve(triangles.size() * 3);
    const int n = int(vertices.size());
    for (const auto& t : triangles) {
        if (t[0] < 0 || t[1] < 0 || t[2] < 0 || t[0] >= n || t[1] >= n || t[2] >= n) continue;
        idx.insert(idx.end(), {t[0], t[1], t[2]});
    }
    if (idx.empty()) return kInvalidId;
    const auto ex = toPl(extras);
    const std::size_t id = w_->addTriangleMesh(pts.data(), pts.size(), idx.data(), idx.size() / 3,
                                               mass, toPl(pos, rot), fixed, ex.data(), ex.size());
    return id == pl::kInvalidBody ? kInvalidId : id;
}

std::size_t PluginWorld::bodyCount() const { return w_->bodyCount(); }
bool PluginWorld::bodyActive(std::size_t id) const { return w_->bodyActive(id); }
void PluginWorld::disableBody(std::size_t id) { w_->disableBody(id); }

BodyTransform PluginWorld::bodyTransform(std::size_t id) const {
    const pl::Pose p = w_->bodyPose(id);
    return BodyTransform{p.p.x, p.p.y, p.p.z, p.q.w, p.q.x, p.q.y, p.q.z};
}

void PluginWorld::placeBody(std::size_t id, const chrono::ChVector3d& pos,
                            const chrono::ChQuaternion<>& rot) {
    w_->placeBody(id, toPl(pos, rot));
}

void PluginWorld::setBodyFixed(std::size_t id, bool fixed) { w_->setBodyFixed(id, fixed); }
bool PluginWorld::bodyFixed(std::size_t id) const { return w_->bodyFixed(id); }
void PluginWorld::setBodyEnabled(std::size_t id, bool enabled) {
    if (id != kInvalidId) w_->setBodyEnabled(id, enabled);
}
void PluginWorld::setBodyKinematic(std::size_t id, bool kinematic) {
    if (id != kInvalidId) w_->setBodyKinematic(id, kinematic);
}
bool PluginWorld::scaleTriangleMesh(std::size_t id, double scale, bool scaleMass) {
    if (id == kInvalidId || !(scale > 0.0)) return false;
    return w_->scaleTriangleMesh(id, scale, scaleMass);
}
std::size_t PluginWorld::addSoftTetra(const SoftBodySpec& spec, const chrono::ChVector3d& pos,
                                      const chrono::ChQuaternion<>& rot) {
    if (spec.tetrahedra.empty() || spec.rest.size() < 4) return kInvalidId;
    std::vector<pl::Vec3> pts;
    pts.reserve(spec.rest.size());
    for (const auto& p : spec.rest) pts.push_back(toPl(p));
    std::vector<int> idx;
    idx.reserve(spec.tetrahedra.size() * 4);
    for (const auto& t : spec.tetrahedra) idx.insert(idx.end(), t.begin(), t.end());
    pl::SoftTetraDesc d;
    d.vertices = pts.data();
    d.vertexCount = pts.size();
    d.tetrahedra = idx.data();
    d.tetraCount = spec.tetrahedra.size();
    d.youngsModulus = spec.young;
    d.poissonsRatio = spec.poisson;
    d.density = spec.density;
    d.dampingTime = spec.dampingTime;
    const std::size_t id = w_->addSoftTetra(d, toPl(pos, rot), spec.fixed);
    if (id == pl::kInvalidBody) return kInvalidId;
    softNodes_[id] = pts.size();
    return withOptions(id, spec.options);
}
bool PluginWorld::isSoftBody(std::size_t id) const { return softNodes_.count(id) != 0; }
std::size_t PluginWorld::softNodeCount(std::size_t id) const {
    const auto it = softNodes_.find(id);
    return it == softNodes_.end() ? 0 : it->second;
}
void PluginWorld::softNodePositions(std::size_t id, std::vector<float>& out) const {
    out.clear();
    const std::size_t n = softNodeCount(id);
    if (n == 0) return;
    std::vector<pl::Vec3> p(n);
    const std::size_t got = std::min(n, w_->softNodePositions(id, p.data(), n));
    out.resize(got * 3);
    for (std::size_t i = 0; i < got; ++i) {
        out[i * 3] = float(p[i].x);
        out[i * 3 + 1] = float(p[i].y);
        out[i * 3 + 2] = float(p[i].z);
    }
}
double PluginWorld::bodyMass(std::size_t id) const { return w_->bodyMass(id); }

chrono::ChVector3d PluginWorld::bodyVelocity(std::size_t id) const {
    return toCh(w_->bodyVelocity(id));
}
chrono::ChVector3d PluginWorld::bodyAngularVelocity(std::size_t id) const {
    return toCh(w_->bodyAngularVelocity(id));
}
chrono::ChVector3d PluginWorld::bodyPointVelocity(std::size_t id,
                                                  const chrono::ChVector3d& point) const {
    return toCh(w_->bodyPointVelocity(id, toPl(point)));
}

void PluginWorld::setBodyVelocity(std::size_t id, const chrono::ChVector3d& linear,
                                  const chrono::ChVector3d& angular) {
    w_->setBodyVelocity(id, toPl(linear), toPl(angular));
}

void PluginWorld::applyForce(std::size_t id, const chrono::ChVector3d& force, double) {
    w_->applyForce(id, toPl(force));
}

void PluginWorld::applyForceAtPoint(std::size_t id, const chrono::ChVector3d& force,
                                    const chrono::ChVector3d& point, double) {
    w_->applyForceAtPoint(id, toPl(force), toPl(point));
}

std::vector<ContactInfo> PluginWorld::activeContacts() const {
    std::vector<pl::Contact> buf(256);
    std::size_t n = w_->contacts(buf.data(), buf.size());
    if (n > buf.size()) {
        buf.resize(n);
        n = std::min(n, w_->contacts(buf.data(), buf.size()));
    }
    std::vector<ContactInfo> out;
    out.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const pl::Contact& c = buf[i];
        ContactInfo info;
        // 子ボディ（固定のボディのプレハブ部品）は持ち主の番号に寄せる。
        // Chrono 側の activeContacts（ContactReport.cpp）と同じ寄せ方で、
        // 外（Scene）が知っている番号だけを返すため。
        info.a = owner(c.a);
        info.b = owner(c.b);
        if (info.a == info.b) continue;  // 同じ持ち主の部品どうし
        info.force = c.force;
        info.normalForce = c.normalForce;
        info.nx = c.normal.x;
        info.ny = c.normal.y;
        info.nz = c.normal.z;
        info.depth = c.depth;
        if (info.a > info.b) {  // 番号順に揃え、法線は a -> b のまま保つ
            std::swap(info.a, info.b);
            info.nx = -info.nx;
            info.ny = -info.ny;
            info.nz = -info.nz;
        }
        out.push_back(info);
    }
    return out;
}

void PluginWorld::setAlias(std::size_t id, std::size_t owner) {
    if (id == owner) return;
    alias_[id] = owner;
}

std::size_t PluginWorld::owner(std::size_t id) const {
    const auto it = alias_.find(id);
    return it == alias_.end() ? id : it->second;
}

std::size_t PluginWorld::withOptions(std::size_t id, const BodyOptions& options) {
    if (id != kInvalidId && !options.gravity) w_->setBodyGravity(id, false);
    // 3 欄とも負（シーンの値に従う）なら呼ばない = 共通の材質のまま。
    if (id != kInvalidId &&
        (options.friction >= 0.0f || options.restitution >= 0.0f || options.rolling >= 0.0f)) {
        w_->setBodySurface(id, options.friction, options.restitution, options.rolling);
    }
    // 質量の分布（v9）は指定があるときだけ呼ぶ（既定 = 形と質量から自動）。
    const auto& in = options.inertia;
    const auto& cm = options.comOffset;
    if (id != kInvalidId && (in.x() > 0.0 || in.y() > 0.0 || in.z() > 0.0 || cm.Length2() > 0.0)) {
        w_->setBodyMassProperties(id, pl::Vec3{in.x(), in.y(), in.z()},
                                  pl::Vec3{cm.x(), cm.y(), cm.z()});
    }
    // 衝突レイヤ（v10）は既定（層 0・当たらない層なし）でないときだけ呼ぶ。
    if (id != kInvalidId && (options.layer != 0 || options.nocollide != 0)) {
        w_->setBodyCollisionLayer(id, options.layer, options.nocollide);
    }
    // 接触の固さ（v11）は指定があるときだけ呼ぶ（負 = エンジンの既定）。
    if (id != kInvalidId && options.young >= 0.0f) w_->setBodyContactStiffness(id, options.young);
    // 面の速度（v8）は零なら呼ばない（既定 = 無し）。
    const auto& v = options.surfaceVelocity;
    if (id != kInvalidId && (v.x() != 0.0 || v.y() != 0.0 || v.z() != 0.0)) {
        w_->setBodySurfaceVelocity(id, pl::Vec3{v.x(), v.y(), v.z()});
    }
    // 折れ線に沿う面の速度（v28）は 2 点以上あるときだけ呼ぶ。
    if (id != kInvalidId && options.surfacePath.size() >= 2) setSurfacePath(id, options);
    // 回転の面の速度（v31）は角速度が零でないときだけ呼ぶ。
    if (id != kInvalidId && options.surfaceSpin.Length2() > 0.0) setSurfaceSpin(id, options);
    // 摩擦モデル（v23）は既定でないときだけ呼ぶ。
    if (id != kInvalidId && options.hasFrictionModel()) {
        warnUnsupportedAnisotropic(*w_, options);
        warnConeAsBox(*w_, options);
        w_->setBodyFrictionModel(id, frictionModelOf(options));
    }
    // 接触点の間引き（v24）は 0 でないときだけ呼ぶ。
    if (id != kInvalidId && options.contactReduce > 0) {
        w_->setBodyContactReduction(id, options.contactReduce);
    }
    // 接触の粘り（v56）は力が正のときだけ呼ぶ。
    if (id != kInvalidId && options.cohesion > 0.0f) {
        warnNoCohesion(*w_, options);
        w_->setBodyCohesion(id, options.cohesion, std::max(0.0f, options.cohesionDist));
    }
    return id;
}

void PluginWorld::setBodyGravity(std::size_t id, bool enabled) { w_->setBodyGravity(id, enabled); }

// ---- ジョイント ----

std::size_t PluginWorld::addJoint(const JointSpec& spec) {
    auto v = [](const chrono::ChVector3d& c) { return pl::Vec3{c.x(), c.y(), c.z()}; };
    pl::JointDesc d;
    d.kind = static_cast<pl::JointKind>(static_cast<int>(spec.type));
    d.a = spec.bodyA;
    d.b = spec.bodyB;
    d.anchor = v(spec.anchor);
    d.axis = v(spec.axis);
    d.distance = spec.distance;
    d.limited = spec.limited;
    d.limitLo = spec.limitLo;
    d.limitHi = spec.limitHi;
    d.motor = static_cast<pl::MotorKind>(static_cast<int>(spec.motor));
    d.motorTarget = spec.motorTarget;
    d.motorTarget2 = spec.motorTarget2;
    d.motorMaxForce = spec.motorMaxForce;
    d.motorCompliance = spec.motorCompliance;
    d.solve = static_cast<pl::FrictionSolve>(spec.solve >= 0 && spec.solve <= 3 ? spec.solve : 0);
    d.captureOnEnable = spec.capture;
    d.stiffness = spec.stiffness;
    d.damping = spec.damping;
    d.breakForce = spec.breakForce;
    d.breakLateral = spec.breakLateral;
    d.ratio = spec.ratio;
    d.pitch = spec.pitch;
    d.epicyclic = spec.epicyclic;
    d.hasAnchor2 = spec.hasAnchor2;
    d.hasAxis2 = spec.hasAxis2;
    d.anchor2 = v(spec.anchor2);
    d.axis2 = v(spec.axis2);
    d.rotStiffness = spec.rotStiffness;
    d.rotDamping = spec.rotDamping;
    d.linCompliance = spec.linCompliance;
    d.rotCompliance = spec.rotCompliance;
    d.linComplianceAxial = spec.linComplianceAxial;
    d.rotComplianceAxial = spec.rotComplianceAxial;
    d.complianceDamping = spec.complianceDamping;
    d.linSlack = spec.linSlack;
    d.rotSlack = spec.rotSlack;
    d.coneAngle1 = spec.coneAngle1;
    d.coneAngle2 = spec.coneAngle2;
    d.friction = spec.friction;
    d.coneFriction = spec.coneFriction;
    // 曲線の点列（v27）。配列は addJoint の間だけ有効（プラグインが写して持つ約束）。
    std::vector<pl::Vec3> pts;
    pts.reserve(spec.points.size());
    for (const auto& p : spec.points) pts.push_back(v(p));
    d.points = pts.empty() ? nullptr : pts.data();
    d.pointCount = pts.size();
    d.tension = spec.tension;
    d.twistLocked = spec.twistLocked;
    // 縄の点の持ち主（v33）。点列は上の pts と同じ並び。
    std::vector<int> owners;
    if (spec.type == JointType::Rope) {
        owners = spec.ropeVia;
        owners.resize(pts.size(), 0);
        d.pointOwners = owners.empty() ? nullptr : owners.data();
    }
    const std::size_t id = w_->addJoint(d);
    return id == pl::kInvalidJoint ? kInvalidJoint : id;
}

void PluginWorld::removeAllJoints() { w_->removeAllJoints(); }

std::size_t PluginWorld::jointCount() const { return w_->jointCount(); }

bool PluginWorld::setJointMotorTarget(std::size_t joint, double target) {
    return w_->setJointMotorTarget(joint, target);
}

bool PluginWorld::jointReaction(std::size_t joint, double& force, double& torque) const {
    force = 0.0;
    torque = 0.0;
    return w_->jointReaction(joint, force, torque);
}

bool PluginWorld::jointBroken(std::size_t joint) const { return w_->jointBroken(joint); }
void PluginWorld::setJointEnabled(std::size_t joint, bool enabled) {
    w_->setJointEnabled(joint, enabled);  // 範囲の外はプラグインが無視する
}
void PluginWorld::setPairContactEnabled(std::size_t a, std::size_t b, bool enabled) {
    if (a == kInvalidId || b == kInvalidId || a == b) return;
    w_->setPairContactEnabled(a, b, enabled);
}
void PluginWorld::addContactRelease(const std::vector<std::size_t>& a,
                                    const std::vector<std::size_t>& b,
                                    const std::vector<std::size_t>& joints,
                                    const std::vector<std::size_t>& wake) {
    if (a.empty() || b.empty() || (joints.empty() && wake.empty())) return;
    w_->addContactRelease(a.data(), a.size(), b.data(), b.size(), joints.data(), joints.size(),
                          wake.data(), wake.size());
}
void PluginWorld::clearContactReleases() { w_->clearContactReleases(); }

bool PluginWorld::rayCast(const chrono::ChVector3d& origin, const chrono::ChVector3d& dir,
                          double maxDist, RayResult& out) {
    pl::RayHit hit;
    if (!w_->rayCast(toPl(origin), toPl(dir), maxDist, hit)) return false;
    out.distance = hit.distance;
    out.px = hit.point.x; out.py = hit.point.y; out.pz = hit.point.z;
    out.nx = hit.normal.x; out.ny = hit.normal.y; out.nz = hit.normal.z;
    out.body = hit.body == pl::kInvalidBody ? hit.body : owner(hit.body);
    return true;
}

bool PluginWorld::supportsDeformableTerrain() const {
    return w_->supports(pl::Feature::DeformableTerrain);
}

bool PluginWorld::setDeformableTerrain(const DeformableTerrainSpec& spec) {
    if (!supportsDeformableTerrain()) return false;
    if (spec.countX < 2 || spec.countZ < 2 ||
        spec.heights.size() != std::size_t(spec.countX) * std::size_t(spec.countZ)) {
        return false;
    }
    pl::DeformableTerrainDesc d;
    d.pose = toPl(spec.position, spec.rotation);
    d.minX = spec.minX;
    d.minZ = spec.minZ;
    d.cell = spec.cell;
    d.countX = spec.countX;
    d.countZ = spec.countZ;
    d.heights = spec.heights.data();
    d.maxDepth = spec.maxDepth;
    d.soil = spec.soil.c_str();
    return w_->setDeformableTerrain(d);
}

std::size_t PluginWorld::terrainHeights(std::vector<double>& out, bool includeLoose) {
    if (out.empty()) return 0;
    return w_->terrainHeights(out.data(), out.size(), includeLoose);
}

std::size_t PluginWorld::looseParticles(std::vector<double>& out, std::size_t max) {
    out.resize(max * 4);
    const std::size_t total = max > 0 ? w_->looseParticles(out.data(), max) : 0;
    out.resize(std::min(total, max) * 4);
    return total;
}

bool PluginWorld::setDiggingTool(std::size_t body, const DiggingToolSpec& tool) {
    if (body == kInvalidId) return false;
    pl::DiggingToolDesc d;
    d.cutA = toPl(tool.cutA);
    d.cutB = toPl(tool.cutB);
    d.topA = toPl(tool.topA);
    d.topB = toPl(tool.topB);
    d.direction = toPl(tool.direction);
    d.options = tool.options.c_str();
    return w_->setDiggingTool(body, d);
}

bool PluginWorld::diggingToolState(std::size_t body, DiggingToolStats& out) {
    pl::DiggingToolState st;
    if (body == kInvalidId || !w_->diggingToolState(body, st)) return false;
    const auto v = [](const pl::Vec3& a) { return chrono::ChVector3d(a.x, a.y, a.z); };
    out.separationForce = v(st.separationForce);
    out.deformationForce = v(st.deformationForce);
    out.contactForce = v(st.contactForce);
    out.soilMass = st.soilMass;
    out.looseMass = st.looseMass;
    out.looseCount = st.looseCount;
    return true;
}

bool PluginWorld::supportsShaftNetwork() const {
    return w_->supports(pl::Feature::ShaftNetwork);
}

bool PluginWorld::setShaftNetwork(const wizengine::physics::ShaftNetworkSpec& spec) {
    netShafts_ = netMotors_ = 0;
    netNodes_ = netPipes_ = netPumps_ = netCylinders_ = netReliefs_ = 0;
    if (!supportsShaftNetwork()) return false;
    if (!spec.springs.empty() ||
        !spec.converters.empty() || !spec.motors.empty() || !spec.bodyLinks.empty() ||
        !spec.angledGears.empty() || spec.housingBody != static_cast<std::size_t>(-1)) {
        LOGW("physics", "plugin shaft network: only shafts, gears, planetaries, clutches, torque "
                        "converters, joint links, electric motors and engines are passed to the plugin - not set");
        return false;
    }
    std::vector<pl::ShaftDesc> shafts;
    for (const auto& s : spec.shafts) shafts.push_back(pl::ShaftDesc{s.inertia, s.w0, s.damping});
    std::vector<pl::ShaftGearDesc> gears;
    for (const auto& g : spec.gears) {
        pl::ShaftGearDesc gd{g.a, g.b, g.ratio};
        gd.ratioTime = g.ratioTime.data();  // v40（表は spec が持ち、呼び出しの間だけ指す）
        gd.ratioValue = g.ratioValue.data();
        gd.ratioCount = std::min(g.ratioTime.size(), g.ratioValue.size());
        gears.push_back(gd);
    }
    std::vector<pl::ShaftPlanetaryDesc> planetaries;  // v38
    for (const auto& p : spec.planetaries) {
        planetaries.push_back(pl::ShaftPlanetaryDesc{p.carrier, p.sun, p.ring, p.k});
    }
    std::vector<pl::ShaftClutchDesc> clutches;  // v39（表は spec が持ち、呼び出しの間だけ指す）
    for (const auto& c : spec.clutches) {
        pl::ShaftClutchDesc k;
        k.a = c.a;
        k.b = c.b;
        k.torqueTime = c.torqueTime.data();
        k.torque = c.torque.data();
        k.torqueCount = std::min(c.torqueTime.size(), c.torque.size());
        k.viscosityTime = c.viscosityTime.data();
        k.viscosity = c.viscosity.data();
        k.viscosityCount = std::min(c.viscosityTime.size(), c.viscosity.size());
        clutches.push_back(k);
    }
    std::vector<pl::ShaftTorqueConverterDesc> converters;  // v47（表は spec が持ち、呼び出しの間だけ指す）
    for (const auto& c : spec.torqueConverters) {
        pl::ShaftTorqueConverterDesc k;
        k.pump = c.pump;
        k.turbine = c.turbine;
        k.geometryRatio = c.geometryRatio.data();
        k.geometry = c.geometry.data();
        k.geometryCount = std::min(c.geometryRatio.size(), c.geometry.size());
        k.efficiencyRatio = c.efficiencyRatio.data();
        k.efficiency = c.efficiency.data();
        k.efficiencyCount = std::min(c.efficiencyRatio.size(), c.efficiency.size());
        k.density = c.density;
        k.diameter = c.diameter;
        converters.push_back(k);
    }
    std::vector<pl::ShaftJointLinkDesc> links;
    for (const auto& l : spec.jointLinks) links.push_back(pl::ShaftJointLinkDesc{l.shaft, l.joint});
    std::vector<pl::ElectricMotorDesc> motors;
    for (const auto& m : spec.electricMotors) {
        motors.push_back(pl::ElectricMotorDesc{m.shaft, m.voltage, m.resistance, m.inductance,
                                               m.torqueConstant, m.emfConstant});
    }
    std::vector<pl::ShaftEngineDesc> engines;
    for (const auto& g : spec.engines) {
        pl::ShaftEngineDesc e;
        e.shaft = g.shaft;
        e.rpm = g.rpm.data();
        e.torque = g.torque.data();
        e.tableCount = std::min(g.rpm.size(), g.torque.size());
        e.defaultTorque = g.defaultTorque;
        e.throttle = g.throttle;
        e.targetRpm = g.targetRpm;
        e.pGain = g.pGain;
        e.dGain = g.dGain;
        e.iGain = g.iGain;
        e.iRange = g.iRange;
        engines.push_back(e);
    }
    std::vector<pl::ShaftCombustionEngineDesc> combustion;  // v51（時刻表は spec が持ち、呼び出しの間だけ指す）
    for (const auto& g : spec.combustionEngines) {
        pl::ShaftCombustionEngineDesc e;
        e.shaft = g.shaft;
        e.displacement = g.displacement;
        e.maxTorque = g.maxTorque;
        e.maxTorqueRpm = g.maxTorqueRpm;
        e.idleRpm = g.idleRpm;
        e.maxRpm = g.maxRpm;
        e.cfr0 = g.cfr0;
        e.cfr1 = g.cfr1;
        e.cfr2 = g.cfr2;
        e.airFuel = g.airFuel;
        e.heatValue = g.heatValue;
        e.volumetric = g.volumetric;
        e.volumetricCurve = g.volumetricCurve;
        e.idleAngle = g.idleAngle;
        e.maxAngle = g.maxAngle;
        e.revolutions = g.revolutions;
        e.throttleTime = g.throttleTime.data();
        e.throttle = g.throttle.data();
        e.throttleCount = std::min(g.throttleTime.size(), g.throttle.size());
        combustion.push_back(e);
    }
    std::vector<pl::HydraulicNodeDesc> nodes;  // v48
    for (const auto& n : spec.hydraulicNodes) nodes.push_back(pl::HydraulicNodeDesc{n.compliance, n.pressure});
    std::vector<pl::HydraulicPipeDesc> pipes;
    for (const auto& p : spec.pipes) {
        pipes.push_back(pl::HydraulicPipeDesc{p.from, p.to, p.length, p.diameter, p.density, p.viscosity, p.flow,
                                              p.maxFlow, p.pumping});
    }
    std::vector<pl::HydraulicPumpDesc> pumps;
    for (const auto& p : spec.pumps) pumps.push_back(pl::HydraulicPumpDesc{p.shaft, p.from, p.to, p.displacement});
    pl::ShaftNetworkDesc d;
    d.hydraulicNodes = nodes.data();
    d.hydraulicNodeCount = nodes.size();
    d.pipes = pipes.data();
    d.pipeCount = pipes.size();
    d.pumps = pumps.data();
    d.pumpCount = pumps.size();
    std::vector<pl::HydraulicCylinderDesc> cyls;  // v49
    for (const auto& y : spec.cylinders) {
        // ジョイントの番号は PluginWorld の番号 = プラグインの番号（addJoint の戻りをそのまま渡している）
        cyls.push_back(pl::HydraulicCylinderDesc{y.joint, y.in, y.out, y.areaIn, y.areaOut});
    }
    std::vector<pl::HydraulicReliefValveDesc> rvs;
    for (const auto& v : spec.reliefValves) {
        rvs.push_back(pl::HydraulicReliefValveDesc{v.node, v.to, v.cracking, v.fullOpen, v.area, v.drains, v.length,
                                                   v.density, v.viscosity});
    }
    d.cylinders = cyls.data();
    d.cylinderCount = cyls.size();
    d.reliefValves = rvs.data();
    d.reliefValveCount = rvs.size();
    std::vector<pl::HydraulicSpoolValveDesc> svs;  // v50（配列は spec のものを指す）
    for (const auto& v : spec.spoolValves) {
        svs.push_back(pl::HydraulicSpoolValveDesc{v.ports.data(), v.ports.size(), v.times.data(), v.times.size(),
                                                  v.groups.data()});
    }
    d.spoolValves = svs.data();
    d.spoolValveCount = svs.size();
    d.tankPressure = spec.tankPressure;
    d.engines = engines.data();
    d.engineCount = engines.size();
    d.combustionEngines = combustion.data();
    d.combustionEngineCount = combustion.size();
    d.shafts = shafts.data();
    d.shaftCount = shafts.size();
    d.gears = gears.data();
    d.gearCount = gears.size();
    d.planetaries = planetaries.data();
    d.planetaryCount = planetaries.size();
    d.clutches = clutches.data();
    d.clutchCount = clutches.size();
    d.torqueConverters = converters.data();
    d.torqueConverterCount = converters.size();
    d.jointLinks = links.data();
    d.jointLinkCount = links.size();
    d.motors = motors.data();
    d.motorCount = motors.size();
    if (!w_->setShaftNetwork(d)) return false;
    netShafts_ = shafts.size();
    netMotors_ = motors.size();
    netNodes_ = nodes.size();
    netPipes_ = pipes.size();
    netPumps_ = pumps.size();
    netCylinders_ = cyls.size();
    netReliefs_ = rvs.size();
    return true;
}

void PluginWorld::setShaftInput(int input, std::size_t index, double value) {
    if (netShafts_ == 0 && netNodes_ == 0 && netPipes_ == 0) return;
    w_->setShaftInput(static_cast<pl::ShaftInput>(input), index, value);
}

bool PluginWorld::readShaftNetwork(wizengine::physics::ShaftNetworkState& out) const {
    if (netShafts_ == 0 && netNodes_ == 0 && netPipes_ == 0) return false;
    std::vector<pl::ShaftState> s(netShafts_);
    std::vector<pl::ElectricMotorState> m(netMotors_);
    if (!w_->shaftNetworkState(s.data(), s.size(), m.data(), m.size())) return false;
    out = wizengine::physics::ShaftNetworkState{};
    for (const auto& x : s) {
        out.w.push_back(x.w);
        out.angle.push_back(x.angle);
    }
    for (const auto& x : m) {
        out.motorCurrent.push_back(x.current);
        out.electricTorque.push_back(x.torque);
    }
    if (netNodes_ + netPipes_ + netPumps_ > 0) {  // 油圧（v48）
        std::vector<double> p(netNodes_);
        std::vector<pl::HydraulicPipeState> q(netPipes_);
        std::vector<pl::HydraulicPumpState> u(netPumps_);
        if (w_->hydraulicState(p.data(), p.size(), q.data(), q.size(), u.data(), u.size())) {
            out.nodePressure = p;
            for (const auto& x : q) out.pipeFlow.push_back(x.flow);
            for (const auto& x : u) {
                out.pumpFlow.push_back(x.flow);
                out.pumpTorque.push_back(x.torque);
            }
        }
    }
    if (netCylinders_ + netReliefs_ > 0) {  // 油圧（v49）
        std::vector<pl::HydraulicCylinderState> c(netCylinders_);
        std::vector<pl::HydraulicReliefValveState> r(netReliefs_);
        if (w_->hydraulicDeviceState(c.data(), c.size(), r.data(), r.size())) {
            for (const auto& x : c) {
                out.cylinderForce.push_back(x.force);
                out.cylinderVelocity.push_back(x.velocity);
            }
            for (const auto& x : r) {
                out.reliefFlow.push_back(x.flow);
                out.reliefOpen.push_back(x.open);
            }
        }
    }
    return true;
}

std::vector<std::size_t> PluginWorld::takeBrokenJoints() {
    std::vector<std::size_t> out;
    std::size_t buf[64];
    // 回数に上限（毎回 64 以上を返し続けるプラグインでも抜ける。65536 本ぶん）。
    for (int round = 0; round < 1024; ++round) {
        const std::size_t n = std::min<std::size_t>(w_->takeBrokenJoints(buf, 64), 64);
        out.insert(out.end(), buf, buf + n);
        if (n < 64) break;
    }
    return out;
}

std::vector<std::pair<std::size_t, std::size_t>> PluginWorld::activeContactPairs() const {
    std::set<std::pair<std::size_t, std::size_t>> pairs;
    for (const ContactInfo& c : activeContacts()) pairs.insert({c.a, c.b});
    return {pairs.begin(), pairs.end()};
}

}  // namespace physics
}  // namespace wizengine
