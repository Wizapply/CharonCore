#include "nodebeam/NodeBeamEdit.h"

#include <algorithm>
#include <cmath>

namespace wizengine {
namespace nodebeam {

int addNode(NodeBeamDesc& d, const Node& n) {
    if (d.nodes.size() >= kMaxNodes) return -1;
    d.nodes.push_back(n);
    clampNodeBeam(d);
    return int(d.nodes.size()) - 1;
}

bool removeNode(NodeBeamDesc& d, int index, int* removedBeams, int* removedWheels) {
    if (index < 0 || std::size_t(index) >= d.nodes.size()) return false;
    int rb = 0, rw = 0;
    // 車輪: ハブ・トレッドなら車輪ごと消す。残る車輪の番号を詰める。
    std::vector<Wheel> wheels;
    for (Wheel w : d.wheels) {
        bool uses = w.hubIn == index || w.hubOut == index;
        for (int t : w.tread) uses = uses || t == index;
        if (uses) {
            ++rw;
            continue;
        }
        auto shift = [index](int& v) {
            if (v > index) --v;
        };
        shift(w.hubIn);
        shift(w.hubOut);
        for (int& t : w.tread) shift(t);
        wheels.push_back(std::move(w));
    }
    d.wheels.swap(wheels);
    std::vector<Beam> beams;
    beams.reserve(d.beams.size());
    for (Beam b : d.beams) {
        if (b.a == index || b.b == index) {
            ++rb;
            continue;
        }
        if (b.a > index) --b.a;
        if (b.b > index) --b.b;
        beams.push_back(b);
    }
    d.beams.swap(beams);
    d.nodes.erase(d.nodes.begin() + index);
    clampNodeBeam(d);
    if (removedBeams) *removedBeams = rb;
    if (removedWheels) *removedWheels = rw;
    return true;
}

int addBeam(NodeBeamDesc& d, int a, int b) {
    const int N = int(d.nodes.size());
    if (a == b || a < 0 || b < 0 || a >= N || b >= N || d.beams.size() >= kMaxBeams) return -1;
    for (const Beam& x : d.beams) {
        if ((x.a == a && x.b == b) || (x.a == b && x.b == a)) return -1;
    }
    const double L = (d.nodes[std::size_t(b)].pos - d.nodes[std::size_t(a)].pos).length();
    // 手本: a か b につながったビーム（body を優先）。
    const Beam* model = nullptr;
    for (const Beam& x : d.beams) {
        if (x.kind != BeamKind::Normal || x.steer) continue;
        if (x.a != a && x.b != a && x.a != b && x.b != b) continue;
        if (!model || (model->role != BeamRole::Body && x.role == BeamRole::Body)) model = &x;
    }
    Beam nb;
    nb.a = a;
    nb.b = b;
    if (model) {
        const double ml = (d.nodes[std::size_t(model->b)].pos - d.nodes[std::size_t(model->a)].pos)
                              .length();
        const double scale = L > 1e-6 && ml > 1e-6 ? ml / L : 1.0;
        nb.k = model->k * scale;
        nb.c = model->c * scale;
        nb.deform = model->deform;
        nb.strength = model->strength;
        nb.role = model->role;
    }
    d.beams.push_back(nb);
    clampNodeBeam(d);
    return int(d.beams.size()) - 1;
}

bool removeBeam(NodeBeamDesc& d, int index) {
    if (index < 0 || std::size_t(index) >= d.beams.size()) return false;
    d.beams.erase(d.beams.begin() + index);
    clampNodeBeam(d);
    return true;
}

int scaleRole(NodeBeamDesc& d, BeamRole role, double k, double c, double deform,
              double strength) {
    auto ok = [](double v) { return std::isfinite(v) && v >= 0.0 && v <= 1e6; };
    if (!ok(k)) k = 1.0;
    if (!ok(c)) c = 1.0;
    if (!ok(deform)) deform = 1.0;
    if (!ok(strength)) strength = 1.0;
    int n = 0;
    for (Beam& b : d.beams) {
        if (b.role != role) continue;
        b.k *= k;
        b.c *= c;
        b.deform *= deform;
        b.strength *= strength;
        ++n;
    }
    clampNodeBeam(d);
    return n;
}

}  // namespace nodebeam
}  // namespace wizengine
