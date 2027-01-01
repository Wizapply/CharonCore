// XR の手（OpenXR の HMD のコントローラ）: 掴む・テレポート・手の印（Scene.h の
// updateXrHands の説明が全体）。
//
// スレッド:
//   * RENDER（updateXrHands）… 手の姿勢から「何を掴むか」を決め（当たりは描画用の最新の
//     姿勢 latestPoses_ と pickVolumes = マウスのクリックと同じ形）、掴んでいる間の目標
//     （手 × 掴んだときの位置関係）を xrGrabs_ へ書く。テレポートと印の描画もここ。
//     触れたトリガー（OnTouch）へは手の位置を積むだけで、判定は PHYSICS（SceneTouch.cpp）。
//     受け取った両手は handSnapshot_ にも 1 組だけ控える（制御器の hand: が handPoses で読む）。
//     UI の板（camera / world の Canvas）のボタンも手のレイで押す（SceneXrUi.cpp の
//     updateXrUi。板を指して引いたトリガーは UI が取り、テレポートにしない）。
//   * PHYSICS（collectXrGrabs）… その目標を OnGrab の候補にする。物を動かすのは
//     イベントアセットの grabPull（SceneEvents.cpp。手から来た掴みは向きも合わせる）。
//
// Chrono には触らない（RENDER スレッドなので）。掴める物の判定も設計値（固定でない・
// ノード＆ビーム構造でない）で見る - 走行中にイベントで固定された物は grabPull が動かさない。
#include "scene/SceneInternal.h"


using namespace scene_detail;

namespace {

namespace veh = wizengine::vehicle;
namespace wxr = wizengine::xr;

// レイで掴める遠さ。
constexpr double kRayLength = 10.0;
// 何も指していないときに見せるレイの長さ。
constexpr double kIdleRay = 1.5;

// 印の色（線形の RGB）とバッチの番号（xrHandBatches_ の並び）。
enum Batch : std::size_t { kHand, kIdle, kHover, kHeld, kTeleOk, kTeleBad, kBatchCount };
constexpr std::size_t kBatchSegments = 96;

scenemath::Vec3 toEigen(const wxr::Vec3& v) { return scenemath::Vec3(v.x, v.y, v.z); }
filament::math::float3 toF3(const wxr::Vec3& v) {
    return {float(v.x), float(v.y), float(v.z)};
}

void addSeg(std::vector<wizengine::BatchShape>& out, const wxr::Vec3& a, const wxr::Vec3& b,
            double width) {
    wizengine::BatchShape s;
    s.a = toF3(a);
    s.b = toF3(b);
    s.width = float(width);
    out.push_back(s);
}

}  // namespace

namespace scene_detail {

double distanceToVolume(const PickVolume& v, const scenemath::Vec3& p) {
    const scenemath::Vec3 c(v.pose.px, v.pose.py, v.pose.pz);
    if (v.sphere) return std::max(0.0, (p - c).norm() - v.radius);
    const scenemath::Quat q(v.pose.qw, v.pose.qx, v.pose.qy, v.pose.qz);
    const scenemath::Vec3 local = q.conjugate() * (p - c);
    scenemath::Vec3 out = scenemath::Vec3::Zero();
    for (int a = 0; a < 3; ++a) out[a] = std::max(0.0, std::abs(local[a]) - v.half[a]);
    return out.norm();
}

}  // namespace scene_detail

void Scene::updateXrHands(std::size_t camera, const wxr::HandInput hands[2],
                          const wxr::Vec3& headWorld) {
    if (camera >= cameras_.size()) return;
    wizengine::Renderer& r = renderer_;
    if (xrHandBatches_.empty()) {
        const filament::math::float3 colors[kBatchCount] = {
            {0.70f, 0.72f, 0.78f},  // 手
            {0.35f, 0.40f, 0.50f},  // 何も指していないレイ
            {0.10f, 0.75f, 1.00f},  // 掴める物を指している
            {1.00f, 0.80f, 0.10f},  // 掴んでいる
            {0.15f, 0.90f, 0.30f},  // テレポートできる
            {0.90f, 0.15f, 0.10f},  // テレポートできない
        };
        for (const auto& c : colors) {
            xrHandBatches_.push_back(r.addLineBatch(c, kBatchSegments, wizengine::Renderer::kLayerScene));
        }
    }

    // ロックの順（objects → editor → poses）を守るため、editor と poses の写しは
    // objects を取る前に済ます（pickBoxAt と同じ）。
    const bool simulating = !editor_.isEditor();
    const std::uint64_t generation = runGeneration();
    const std::vector<ed::PrefabDesc> prefabs = editor_.prefabAssets();
    std::vector<BodyTransform> poses;
    {
        std::lock_guard<std::mutex> pl(poseMutex_);
        poses = latestPoses_;
    }
    const double now = wizengine::steadyNowSeconds();
    {
        HandSnapshot snap;
        snap.time = now;
        snap.generation = generation;
        for (int h = 0; h < 2; ++h) {
            const wxr::HandInput& in = hands[h];
            if (!in.tracked) continue;
            HandPose& p = snap.hands[h];
            p = HandPose{true,
                         {in.gripPos.x, in.gripPos.y, in.gripPos.z},
                         {in.gripRot.w, in.gripRot.x, in.gripRot.y, in.gripRot.z},
                         {in.vel.x, in.vel.y, in.vel.z}};
        }
        std::lock_guard<std::mutex> hl(handMutex_);
        handSnapshot_ = snap;
    }

    // ボタンとスティックは、ゲームパッドと同じ口で制御器とイベントへ（SceneInput.cpp）。
    for (int h = 0; h < 2; ++h) postPad(wizengine::pad::kPads + h, camera, hands[h].input);

    std::vector<wizengine::BatchShape> shapes[kBatchCount];
    XrGrabTarget targets[2];
    bool teleported = false;

    // UI の板（手のレイで指す・トリガーで押す）。オブジェクト一覧のロックの外で済ます
    // （UiState と板の置き方だけを読む）。物を掴んでいる手は UI を指さない（前のフレームの
    // 掴み = この後で離しても 1 フレーム遅れるだけ）。
    XrUiRay uiRays[2];
    const bool holding[2] = {xrHold_[0].held, xrHold_[1].held};
    updateXrUi(camera, hands, simulating, holding, uiRays);

    auto lk = lockObjects();
    CameraObject& cam = *cameras_[camera];
    const bool walking = cam.isXr() && cam.xrDesign().body < 0;

    // 掴める物か（生きている・設計で固定でない・掴めない印が無い・ノード＆ビーム構造の代理でない）。
    auto grabbable = [&](std::size_t i) {
        if (i >= boxes_.size() || i >= poses.size()) return false;
        const GameObject& o = boxes_[i];
        return o.alive && o.physId != GameObject::kInvalidId && !o.desc.fixed &&
               o.desc.grabbable && o.desc.nodebeam.empty();
    };

    std::vector<PickVolume> volumes;
    for (int h = 0; h < 2; ++h) {
        const wxr::HandInput& in = hands[h];
        XrHandHold& st = xrHold_[std::size_t(h)];

        // ---- 離す: ボタンを離した・世代が変わった・物が消えた・手を見失った --------
        if (st.held && (!in.grab || !in.tracked || !simulating || st.generation != generation ||
                        !grabbable(st.index))) {
            if (controllers_[camera]->selected() == st.index) {
                controllers_[camera]->setSelected(BoxController::kNone);
            }
            st.held = false;
        }

        // 指す向き（aim が無ければ握りの向き）。
        const wxr::Vec3 aimPos = in.aimTracked ? in.aimPos : in.gripPos;
        const veh::Quat aimRot = in.aimTracked ? in.aimRot : in.gripRot;
        const wxr::Vec3 aimDir = aimRot.rotate(wxr::Vec3{0.0, 0.0, -1.0});

        // ---- 掴める候補（手の近く → 無ければレイの先）------------------------------
        std::size_t candidate = BoxController::kNone;
        bool candidateNear = false;
        double candidateRay = 0.0;
        if (!st.held && simulating && in.tracked) {
            const scenemath::Vec3 grip = toEigen(in.gripPos);
            double bestNear = kHandNearDistance;
            double bestCenter = 0.0;
            const scenemath::Vec3 ro = toEigen(aimPos);
            const scenemath::Vec3 rd = toEigen(aimDir).normalized();
            double bestRay = kRayLength;
            std::size_t rayHit = BoxController::kNone;
            for (std::size_t i = 0; i < boxes_.size(); ++i) {
                if (!grabbable(i)) continue;
                volumes.clear();
                pickVolumes(boxes_[i].desc, poses[i], prefabs, volumes);
                for (const PickVolume& v : volumes) {
                    const double d = distanceToVolume(v, grip);
                    const double center =
                        (grip - scenemath::Vec3(v.pose.px, v.pose.py, v.pose.pz)).norm();
                    // 中にいる物が複数あれば中心の近い方（小さな物を大きな物の中から拾える）。
                    if (d < bestNear || (d == 0.0 && bestNear == 0.0 && center < bestCenter)) {
                        bestNear = d;
                        bestCenter = center;
                        candidate = i;
                        candidateNear = true;
                    }
                    const double t = v.sphere ? scenemath::rayHitsSphere(ro, rd, v.pose, v.radius)
                                              : scenemath::rayHitsBox(ro, rd, v.pose, v.half);
                    if (t >= 0.0 && t < bestRay) {
                        bestRay = t;
                        rayHit = i;
                    }
                }
            }
            if (!candidateNear && rayHit != BoxController::kNone) {
                candidate = rayHit;
                candidateRay = bestRay;
            }
        }

        // ---- 掴む（握りボタンを押した瞬間）--------------------------------------------
        const bool pressed = in.grab && !st.wasGrab;
        if (pressed && candidate != BoxController::kNone) {
            // もう片方の手が同じ物を持っていれば持ち替える。
            XrHandHold& other = xrHold_[std::size_t(1 - h)];
            if (other.held && other.index == candidate) other.held = false;
            const BodyTransform& t = poses[candidate];
            const veh::Quat inv = in.gripRot.conjugate();
            st.held = true;
            st.index = candidate;
            st.generation = generation;
            st.relPos = inv.rotate(wxr::Vec3{t.px, t.py, t.pz} - in.gripPos);
            st.relRot = (inv * veh::Quat{t.qw, t.qx, t.qy, t.qz}).normalized();
            controllers_[camera]->setSelected(candidate);  // 掴んだ物を光らせる
        }

        // ---- 掴んでいる間の目標 ------------------------------------------------------
        if (st.held) {
            const wxr::Vec3 p = in.gripPos + in.gripRot.rotate(st.relPos);
            const veh::Quat q = (in.gripRot * st.relRot).normalized();
            XrGrabTarget& g = targets[h];
            g.valid = true;
            g.camera = camera;
            g.index = st.index;
            g.pos[0] = p.x;
            g.pos[1] = p.y;
            g.pos[2] = p.z;
            g.rot[0] = q.w;
            g.rot[1] = q.x;
            g.rot[2] = q.y;
            g.rot[3] = q.z;
            g.vel[0] = in.vel.x;
            g.vel[1] = in.vel.y;
            g.vel[2] = in.vel.z;
            g.angVel[0] = in.angVel.x;
            g.angVel[1] = in.angVel.y;
            g.angVel[2] = in.angVel.z;
            g.time = now;
        }

        // ---- 触れる（OnTouch。掴める物かどうかは見ない）--------------------------------
        // 物を掴んでいる手と見失った手は、何にも触れていない。
        TouchSample touch;
        touch.down = simulating && in.tracked && !st.held;
        touch.camera = camera;
        touch.hand[0] = in.gripPos.x;
        touch.hand[1] = in.gripPos.y;
        touch.hand[2] = in.gripPos.z;
        pushTouchSample(cameras_.size() + std::size_t(h), touch);

        // ---- テレポート（トリガーで狙い、離したら跳ぶ）---------------------------------
        // 板を指して引いたトリガーは UI のもの（離すまで狙わない・跳ばない）。
        const XrUiRay& uiRay = uiRays[h];
        std::vector<wxr::Vec3> arc;
        if (uiRay.captured) {
            st.aimValid = false;
        } else if (in.teleport && in.tracked && walking) {
            wxr::Vec3 hit, normal;
            st.aimValid = xrTeleportArc(aimPos, aimDir, arc, hit, normal);
            st.aimHit = hit;
        } else if (!in.teleport && st.wasTeleport) {
            if (st.aimValid && walking && !teleported) {
                teleported = cam.xrTeleport(st.aimHit, headWorld);
            }
            st.aimValid = false;
        } else {
            st.aimValid = false;
        }
        st.wasGrab = in.grab;
        st.wasTeleport = in.teleport;

        // ---- 印 --------------------------------------------------------------------
        if (!in.tracked) continue;
        // 手: 握りの前後に伸びる短い柄（指す向きへ少し長く）。
        const wxr::Vec3 fwd = in.gripRot.rotate(wxr::Vec3{0.0, 0.0, -1.0});
        const Batch handBatch = st.held ? kHeld : (candidateNear ? kHover : kHand);
        if (!in.modelShown || handBatch != kHand) {
            addSeg(shapes[handBatch], in.gripPos - fwd * 0.05, in.gripPos + fwd * 0.07, 0.028);
        }
        if (!arc.empty()) {
            auto& list = shapes[st.aimValid ? kTeleOk : kTeleBad];
            for (std::size_t i = 1; i < arc.size(); ++i) addSeg(list, arc[i - 1], arc[i], 0.012);
            if (st.aimValid) {
                // 着地点の輪（水平、半径 0.3 m）。
                constexpr int kRing = 20;
                for (int k = 0; k < kRing; ++k) {
                    const double a0 = 2.0 * scenemath::kPi * k / kRing;
                    const double a1 = 2.0 * scenemath::kPi * (k + 1) / kRing;
                    const wxr::Vec3 o = st.aimHit + wxr::Vec3{0.0, 0.01, 0.0};
                    addSeg(list, o + wxr::Vec3{0.3 * std::cos(a0), 0.0, 0.3 * std::sin(a0)},
                           o + wxr::Vec3{0.3 * std::cos(a1), 0.0, 0.3 * std::sin(a1)}, 0.015);
                }
            }
        } else if (st.held) {
            // 離れた物を掴んでいれば、手から物までレイを引く。
            const BodyTransform& t = poses[st.index];
            const wxr::Vec3 obj{t.px, t.py, t.pz};
            if ((obj - aimPos).length() > 0.2) addSeg(shapes[kHeld], aimPos, obj, 0.004);
        } else if (uiRay.onPlate && (candidate == BoxController::kNone || candidateNear ||
                                     uiRay.distance < candidateRay)) {
            // UI の板を指している: 手から板の上の点までのレイと、その点の小さな輪
            // （ボタンの上 = 水色、押している = 黄、板だけ = 暗い青）。
            auto& list = shapes[uiRay.pressed ? kHeld : (uiRay.overButton ? kHover : kIdle)];
            addSeg(list, aimPos, uiRay.point, 0.003);
            constexpr int kRing = 12;
            constexpr double kRadius = 0.012;
            // 板の面から手の側へ少し浮かせる（面に埋もれてちらつかない）。
            const wxr::Vec3 o = uiRay.point - aimDir * 0.004;
            for (int k = 0; k < kRing; ++k) {
                const double a0 = 2.0 * scenemath::kPi * k / kRing;
                const double a1 = 2.0 * scenemath::kPi * (k + 1) / kRing;
                addSeg(list,
                       o + uiRay.right * (kRadius * std::cos(a0)) + uiRay.up * (kRadius * std::sin(a0)),
                       o + uiRay.right * (kRadius * std::cos(a1)) + uiRay.up * (kRadius * std::sin(a1)),
                       0.003);
            }
        } else if (candidate != BoxController::kNone && !candidateNear) {
            addSeg(shapes[kHover], aimPos, aimPos + aimDir * candidateRay, 0.004);
        } else if (simulating) {
            addSeg(shapes[kIdle], aimPos, aimPos + aimDir * kIdleRay, 0.003);
        }
    }
    lk.unlock();

    {
        std::lock_guard<std::mutex> g(xrGrabMutex_);
        xrGrabs_[0] = targets[0];
        xrGrabs_[1] = targets[1];
    }
    for (std::size_t b = 0; b < kBatchCount; ++b) r.setLineBatch(xrHandBatches_[b], shapes[b]);
    if (teleported) LOGI("xr", "teleported (camera %zu)", camera);
}

void Scene::handPoses(HandPose out[2]) {
    HandSnapshot snap;
    {
        std::lock_guard<std::mutex> hl(handMutex_);
        snap = handSnapshot_;
    }
    // 途絶えた（HMD を外した）・前の走行の手は使わない。
    const bool fresh = snap.generation == runGeneration() &&
                       wizengine::steadyNowSeconds() - snap.time <= kHandStaleSeconds;
    for (int h = 0; h < 2; ++h) out[h] = fresh ? snap.hands[h] : HandPose{};
}

bool Scene::xrTeleportArc(const wxr::Vec3& origin, const wxr::Vec3& dir,
                          std::vector<wxr::Vec3>& points, wxr::Vec3& hit, wxr::Vec3& normal) {
    // 投げた点の軌跡（初速 7 m/s・重力 9.81 m/s² 下向き・0.04 s 刻みで最大 2.4 s）。
    constexpr double kSpeed = 7.0;
    constexpr double kGravity = 9.81;
    constexpr double kStep = 0.04;
    constexpr int kMaxSteps = 60;
    // 着地できる面の傾き（法線の上向きの成分 = cos 40°）。
    constexpr double kMinUp = 0.766;

    const bool groundOn = ground_.enabled;
    const wxr::Vec3 groundPoint{ground_.position.x, ground_.position.y, ground_.position.z};
    const scenemath::Quat gq = scenemath::quatFromEulerDegrees(
        ground_.rotation.x, ground_.rotation.y, ground_.rotation.z);
    const veh::Quat groundRot{gq.w(), gq.x(), gq.y(), gq.z()};
    const wxr::Vec3 groundUp = groundRot.rotate(wxr::Vec3{0.0, 1.0, 0.0});
    const double groundHalf = ground_.half;
    wizengine::terrain::TerrainFrame frame;
    std::shared_ptr<const wizengine::terrain::HeightField> field;
    if (hasTerrain_) {
        field = terrainField(&frame);
        if (field && !field->valid()) field.reset();
    }

    const double dl = dir.length();
    if (!(dl > 1e-9)) return false;
    const wxr::Vec3 v0 = dir * (kSpeed / dl);
    points.clear();
    points.push_back(origin);
    wxr::Vec3 prev = origin;
    for (int i = 1; i <= kMaxSteps; ++i) {
        const double t = kStep * i;
        const wxr::Vec3 p = origin + v0 * t + wxr::Vec3{0.0, -0.5 * kGravity * t * t, 0.0};
        const wxr::Vec3 seg = p - prev;
        const double len = seg.length();
        double best = len + 1.0;  // 線分の上の距離（一番手前の当たり）
        wxr::Vec3 bestN{0.0, 1.0, 0.0};
        // 地面の面（置き場所の広さの中だけ）。
        if (groundOn && len > 1e-9) {
            const double da = (prev - groundPoint).dot(groundUp);
            const double db = (p - groundPoint).dot(groundUp);
            if (da >= 0.0 && db < 0.0) {
                const double f = da / (da - db);
                const wxr::Vec3 q = prev + seg * f;
                const wxr::Vec3 local = groundRot.rotateBack(q - groundPoint);
                if (std::fabs(local.x) <= groundHalf && std::fabs(local.z) <= groundHalf) {
                    best = f * len;
                    bestN = groundUp;
                }
            }
        }
        // テレイン（格子のローカルで線分を撃つ）。
        if (field && len > 1e-9) {
            const wizengine::terrain::Vec3 lo = frame.toLocal(wizengine::terrain::Vec3{prev.x, prev.y, prev.z});
            const wizengine::terrain::Vec3 ld =
                frame.dirToLocal(wizengine::terrain::Vec3{seg.x / len, seg.y / len, seg.z / len});
            double tt = 0.0;
            wizengine::terrain::Vec3 n = wizengine::terrain::Vec3::Zero();
            const bool terrainHit = field->raycast(lo, ld, len, tt, n);
            if (terrainHit && tt < best) {
                best = tt;
                const wizengine::terrain::Vec3 wn = frame.dirToWorld(n);
                bestN = wxr::Vec3{wn.x(), wn.y(), wn.z()};
            }
        }
        if (best <= len) {
            hit = prev + seg * (best / len);
            const double nl = bestN.length();
            normal = nl > 1e-9 ? bestN * (1.0 / nl) : wxr::Vec3{0.0, 1.0, 0.0};
            points.push_back(hit);
            return normal.y >= kMinUp;
        }
        points.push_back(p);
        prev = p;
        if (p.y < -50.0) break;
    }
    return false;
}

void Scene::collectXrGrabs(std::vector<PointerGrab>& out) {
    XrGrabTarget targets[2];
    {
        std::lock_guard<std::mutex> g(xrGrabMutex_);
        targets[0] = xrGrabs_[0];
        targets[1] = xrGrabs_[1];
    }
    const double now = wizengine::steadyNowSeconds();
    for (const XrGrabTarget& t : targets) {
        if (!t.valid || now - t.time > kHandStaleSeconds) continue;
        if (t.index >= boxes_.size() || !boxes_[t.index].alive) continue;
        const GameObject& o = boxes_[t.index];
        if (o.physId == GameObject::kInvalidId) continue;
        PointerGrab g;
        g.valid = true;
        g.camera = t.camera;
        g.index = t.index;
        g.physId = o.physId;
        const BodyTransform tr = physics_.bodyTransform(o.physId);
        g.objX = tr.px;
        g.objY = tr.py;
        g.objZ = tr.pz;
        g.tgtX = t.pos[0];
        g.tgtY = t.pos[1];
        g.tgtZ = t.pos[2];
        g.hand = true;
        g.qw = t.rot[0];
        g.qx = t.rot[1];
        g.qy = t.rot[2];
        g.qz = t.rot[3];
        g.hvx = t.vel[0];
        g.hvy = t.vel[1];
        g.hvz = t.vel[2];
        g.hwx = t.angVel[0];
        g.hwy = t.angVel[1];
        g.hwz = t.angVel[2];
        out.push_back(g);
    }
}
