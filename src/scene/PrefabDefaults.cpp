#include "scene/PrefabDefaults.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include "scene/SceneMath.h"

namespace wizengine {
namespace editor {

namespace {
const Color3 kTire{0.03f, 0.03f, 0.035f};
}  // namespace

PrefabDesc vehicleWheelPrefab(const BodyDesc& body, const std::string& name) {
    PrefabDesc d;
    d.name = name;
    if (!body.hasVehicle) return d;
    for (std::size_t a = 0; a < body.vehicle.axles.size(); ++a) {
        const auto& axle = body.vehicle.axles[a];
        const double r = axle.tire.radius, w = axle.tire.width;
        for (int side = -1; side <= 1; side += 2) {
            PartDesc tire;
            tire.name = "tire_" + std::to_string(a) + (side < 0 ? "L" : "R");
            tire.kind = PartKind::Cylinder;
            tire.size = {w, 2.0 * r, 2.0 * r};
            tire.color = kTire;
            tire.socket = "wheel:" + std::to_string(a) + (side < 0 ? ":L" : ":R");
            d.parts.push_back(tire);
        }
    }
    return d;
}

bool prefabLocalBounds(const PrefabDesc& prefab, Vec3d& lo, Vec3d& hi) {
    const double inf = std::numeric_limits<double>::infinity();
    scenemath::Vec3 mn(inf, inf, inf), mx(-inf, -inf, -inf);
    bool any = false;
    for (const PartDesc& p : prefab.parts) {
        if (!p.socket.empty() || p.kind == PartKind::Mesh) continue;
        scenemath::Vec3 h;
        if (p.kind == PartKind::Box) {
            h = scenemath::Vec3(p.size.x, p.size.y, p.size.z) * 0.5;
        } else if (p.kind == PartKind::Sphere) {
            h = scenemath::Vec3(p.size.x, p.size.x, p.size.x) * 0.5;
        } else {  // 円柱: 軸 X
            h = scenemath::Vec3(p.size.x, p.size.y, p.size.y) * 0.5;
        }
        const scenemath::Quat q =
            scenemath::quatFromEulerDegrees(p.rotation.x, p.rotation.y, p.rotation.z);
        const scenemath::Vec3 c(p.position.x, p.position.y, p.position.z);
        for (int k = 0; k < 8; ++k) {
            const scenemath::Vec3 corner((k & 1) ? h.x() : -h.x(), (k & 2) ? h.y() : -h.y(),
                                         (k & 4) ? h.z() : -h.z());
            const scenemath::Vec3 w = c + q * corner;
            mn = scenemath::Vec3(std::min(mn.x(), w.x()), std::min(mn.y(), w.y()),
                                 std::min(mn.z(), w.z()));
            mx = scenemath::Vec3(std::max(mx.x(), w.x()), std::max(mx.y(), w.y()),
                                 std::max(mx.z(), w.z()));
        }
        any = true;
    }
    if (!any) return false;
    lo = {mn.x(), mn.y(), mn.z()};
    hi = {mx.x(), mx.y(), mx.z()};
    return true;
}

}  // namespace editor
}  // namespace wizengine
