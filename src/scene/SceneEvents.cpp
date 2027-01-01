// マウスの掴み（対象とカーソルの指す点）と、イベントアセットの実行。
// すべて PHYSICS スレッド。グラフ本体は EditorState、ここは実行するだけ。
#include "scene/SceneInternal.h"

#include "scene/SharedAssetFile.h"

#include <filesystem>

using namespace chrono;
using namespace scene_detail;

// ---- マウスの掴み（PHYSICS スレッド）---------------------------------------
// 「どの物を、カーソルのどの点へ」を出すだけ。実際に動かすのはエディタの
// 置き直し（BoxControlComponent）か、イベントアセットの grabPull アクション。

void Scene::ensureGrabState() {
    if (grabDepths_.size() == cameras_.size()) return;
    grabDepths_.assign(cameras_.size(), GrabDepth{});
    grabLines_.clear();
    for (std::size_t i = 0; i < cameras_.size(); ++i) {
        grabLines_.push_back(std::make_unique<GrabLine>());
    }
}

bool Scene::pointerGrab(std::size_t cameraIndex, PointerGrab& out) {
    out = PointerGrab{};
    ensureGrabState();
    if (cameraIndex >= cameras_.size()) return false;

    BoxController& ctl = *controllers_[cameraIndex];
    const std::size_t sel = ctl.selected();
    GrabDepth& depth = grabDepths_[cameraIndex];
    if (sel >= boxes_.size() || !boxes_[sel].alive) {
        depth.valid = false;
        return false;
    }

    double ndcX = 0.0, ndcY = 0.0;
    if (!ctl.pointer(ndcX, ndcY)) {
        // 掴んでいない = 次に掴んだときは奥行きを測り直す。エディタでは
        // 離しても選択が残るので、これが無いと前回のカメラ向きで測った
        // 奥行きを使い回してしまう。
        depth.held = false;
        return false;
    }

    const std::size_t physId = boxes_[sel].physId;
    if (physId == GameObject::kInvalidId) return false;
    const BodyTransform tr = physics_.bodyTransform(physId);

    // Camera basis and the point under the cursor, both from the shared Eigen
    // helpers so picking and dragging cannot drift apart.
    // カーソルを通るレイも一緒に取る（下の平面との交差で使う）。
    scenemath::Basis basis;
    scenemath::Vec3 dir;
    if (!cameraRay(cameraIndex, ndcX, ndcY, basis, dir)) return false;

    // Depth of the object when it was grabbed: the target rides on the plane
    // at that depth, so the object stays under the cursor without being
    // pulled towards or away from the camera.
    const scenemath::Vec3 objPos(tr.px, tr.py, tr.pz);
    if (!depth.valid || depth.sel != sel || !depth.held) {
        depth.valid = true;
        depth.held = true;
        depth.sel = sel;
        depth.z = std::max(0.1, (objPos - basis.eye).dot(basis.forward));
    }

    // Ray through the cursor, hit against that plane. Absolute, so the target
    // is exactly under the cursor every step - no drift.
    const double along = dir.dot(basis.forward);
    if (along <= 1e-6) return false;
    const scenemath::Vec3 target = basis.eye + dir * (depth.z / along);

    out.valid = true;
    out.camera = cameraIndex;
    out.index = sel;
    out.physId = physId;
    out.objX = objPos.x();
    out.objY = objPos.y();
    out.objZ = objPos.z();
    out.tgtX = target.x();
    out.tgtY = target.y();
    out.tgtZ = target.z();
    out.touch = ctl.pointerIsTouch();
    return true;
}

void Scene::setGrabLine(std::size_t cameraIndex, bool on, double ax, double ay,
                        double az, double bx, double by, double bz) {
    ensureGrabState();
    if (cameraIndex >= grabLines_.size()) return;
    GrabLine& l = *grabLines_[cameraIndex];
    l.ax.store(ax);
    l.ay.store(ay);
    l.az.store(az);
    l.bx.store(bx);
    l.by.store(by);
    l.bz.store(bz);
    l.on.store(on);
}

void Scene::clearGrabLines() {
    ensureGrabState();
    for (auto& l : grabLines_) l->on.store(false);
}

bool Scene::grabLine(std::size_t cameraIndex, double* from3,
                     double* to3) const {
    if (cameraIndex >= grabLines_.size()) return false;
    const GrabLine& l = *grabLines_[cameraIndex];
    from3[0] = l.ax.load();
    from3[1] = l.ay.load();
    from3[2] = l.az.load();
    to3[0] = l.bx.load();
    to3[1] = l.by.load();
    to3[2] = l.bz.load();
    return l.on.load();
}

// ---- イベントグラフの実行 ---------------------------------------------------
// すべて PHYSICS スレッド。シミュレートの 1 サブステップごとに、トリガーを
// 判定してワイヤー先のアクションを実行する 1 段だけの評価（アクション →
// アクションの連鎖は無い）。グラフ本体は EditorState、ここは実行するだけ。

namespace {

// 既定のマウス操作スクリプト。「掴んでいる間、カーソルへ引き寄せる」だけの
// 2 ノード。エンジンには焼き込まず、シーンのアセットとして持つ - 動きは全部
// ノードで説明できる、という整理のため。付け先はワールド（誰が何を掴んでも
// 効く）で、対象を書いていない（target = -1）ので「掴んだ物」に働く。
// pickup はマウスと XR の手、pickup_touch は指（ブラウザのタッチ・スマホの画面
// モード）を受ける（OnGrab の source）= 入力ごとに強さを変えたり片方だけ外したりできる。
ed::EventAssetDesc defaultPickupAsset(const char* name, const char* source) {
    ed::EventAssetDesc a;
    a.name = name;
    ed::NodeDesc trigger;
    trigger.id = 1;
    trigger.kind = ed::NodeKind::OnGrab;
    trigger.text = source;
    trigger.x = 40.0;
    trigger.y = 40.0;
    ed::NodeDesc action;
    action.id = 2;
    action.kind = ed::NodeKind::GrabPull;
    action.x = 300.0;
    action.y = 40.0;
    action.value = 1.0;  // 引き寄せる強さの倍率
    a.nodes.push_back(trigger);
    a.nodes.push_back(action);
    a.wires.push_back({1, 2});
    return a;
}

}  // namespace

void Scene::resetEventsToDefaults() {
    std::vector<ed::EventAssetDesc> assets;
    assets.push_back(defaultPickupAsset(kMouseEventAsset, "mouse|hand"));
    assets.push_back(defaultPickupAsset(kTouchEventAsset, "touch"));
    // カメラのマウス操作（camera_control）は付けない: エディタカメラは組み込みで動き、他の
    // カメラをシミュレート中に動かしたいシーンだけが自分で付ける（CameraControlComponent）。
    editor_.setEventAssets(std::move(assets),
                           std::vector<std::string>{kMouseEventAsset, kTouchEventAsset});
    // オブジェクト側の付け先も落とす（アセットが総取っ替えになったので、
    // 残っていると存在しない名前を指し続ける）。
    {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        for (auto& o : boxes_) o.desc.events.clear();
    }
    resetGraphRuntime();
}

void Scene::detachEventFromObjects(const std::string& name) {
    std::lock_guard<std::mutex> lk(objectsMutex_);
    for (auto& o : boxes_) {
        o.desc.events.erase(
            std::remove(o.desc.events.begin(), o.desc.events.end(), name),
            o.desc.events.end());
    }
}

int Scene::graphTarget(const ed::NodeDesc& node, const GraphContext& ctx) {
    if (node.target >= 0) return node.target;   // 番号を書いてあればそれ
    if (ctx.object >= 0) return ctx.object;     // トリガーが指した物
    return ctx.self;                            // 付いている相手（-1 = 無し）
}

void Scene::rebuildGraphInstances() {
    graphRt_.instances.clear();
    auto findAsset = [this](const std::string& name) {
        for (std::size_t i = 0; i < graphRt_.assets.size(); ++i) {
            if (graphRt_.assets[i].name == name) return i;
        }
        return graphRt_.assets.size();  // 見つからない
    };
    // ワールドに付いているぶん（owner = -1）。
    for (const auto& name : editor_.worldEvents()) {
        const std::size_t a = findAsset(name);
        if (a < graphRt_.assets.size()) {
            graphRt_.instances.push_back({a, -1});
        }
    }
    // オブジェクトに付いているぶん。同じアセットを何個のオブジェクトに
    // 付けてもよく、1 個のオブジェクトに何本付けてもよい。
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        if (!boxes_[i].alive) continue;
        for (const auto& name : boxes_[i].desc.events) {
            const std::size_t a = findAsset(name);
            if (a < graphRt_.assets.size()) {
                graphRt_.instances.push_back({a, int(i)});
            }
        }
    }
    // 接触の走査と掴みの計算が要るか（そのトリガーを使っているアセットが付いているか）。
    // 一覧（assets / instances）だけで決まるので、作り直したここで 1 回だけ数える
    // （runEventGraph が毎ステップ全ノードを数え直さない）。
    graphRt_.wantContacts = false;
    graphRt_.wantGrabs = false;
    graphRt_.wantTouches = false;
    graphRt_.touchAny = false;
    graphRt_.touchTargets.clear();
    for (const auto& inst : graphRt_.instances) {
        for (const auto& n : graphRt_.assets[inst.asset].nodes) {
            if (n.kind == ed::NodeKind::OnCollision) graphRt_.wantContacts = true;
            if (n.kind == ed::NodeKind::OnGrab) graphRt_.wantGrabs = true;
            // 発火していない間も 0 を書く（runInputVars）。
            if (n.kind == ed::NodeKind::SetVar && n.prop == "while" && !n.element.empty()) {
                graphRt_.whileVars.emplace(n.element, 0.0);
            }
            if (n.kind == ed::NodeKind::OnTouch) {
                // 見る物だけを調べる（ワールドに付けて番号も無ければ全部）。
                const int want = n.target >= 0 ? n.target : inst.owner;
                graphRt_.wantTouches = true;
                if (want < 0) graphRt_.touchAny = true;
                else graphRt_.touchTargets.insert(want);
            }
        }
    }
    touchWanted_.store(graphRt_.wantTouches);
    if (!graphRt_.wantTouches) clearTouches();
    prepareMotions();
}

void Scene::refreshGraph() {
    // グラフが変わっていたら一覧を取り直す。タイマー等は（アセット名, 付け先,
    // ノード id）で引くので、シミュレート中の編集でも残りの状態は保たれる。
    const std::uint64_t v = editor_.graphVersion();
    if (v == graphRt_.version) return;
    graphRt_.version = v;
    graphRt_.assets = editor_.eventAssets();
    rebuildGraphInstances();
    compileUiNodes();  // SetUiProp の性質と値を解いて持つ（SceneUiEvents.cpp）
}

void Scene::runEventGraph(double dt) {
    // 引っぱり線は毎ステップ消してから、grabPull が引いたぶんだけ点ける
    // （スクリプトが無ければ線も出ない = 何も起きていないことが見える）。
    clearGrabLines();
    collectUiClicks();  // このステップのボタンのクリック（付いたアセットが無くても取り出す）
    collectMessages();  // 届いたメッセージ（同じく、受けるノードが無くても取り出す）
    beginMotionStep(simClock_ + dt);  // 最後まで流れたモーション（時刻はこのステップの終わり）

    refreshGraph();
    if (graphRt_.instances.empty()) {
        graphRt_.startFired = true;  // 後から足した OnSimStart を発火させない
        graphRt_.brokenJoints.clear();
        finishMotionStep(simClock_ + dt);
        publishCameraRigs();
        return;
    }

    // 接触の走査と掴みの計算は「そのトリガーを使っているアセットが付いて
    // いるときだけ」（どちらもタダではない）。一覧を作り直したときに数えてある
    // （rebuildGraphInstances。assets / instances はそこと resetGraphRuntime でしか変わらない）。
    const bool wantContacts = graphRt_.wantContacts;
    const bool wantGrabs = graphRt_.wantGrabs;

    // 今ステップの接触をオブジェクト番号のペア（-1 = 地面）に引き直し、
    // 触れ始めたばかりのものだけを「ぶつかった」候補として残す。NSC では
    // 積まれているだけでも毎ステップ接触が立つので、続いている接触は候補にしない
    // （乗っているだけで発火し続けないように）。ペアごとに一番強い接触点の力と
    // 法線も持つ（OnCollision の「最小接触力」「向き」の絞り込みに使う）。
    //
    // **ぶつかった瞬間は 1 ステップではなく、触れてから kCollisionEnterSeconds の
    // 間**: 接触はエンベロープ（面が実際に触れる数 mm 手前）で先にでき、ゆっくり
    // 着地した物（跳ねる球の小さな跳ね・そっと置いた物）はその最初のステップの力が
    // ほぼ 0 になる。1 ステップだけ見ると最小接触力（minforce）で落とされ、その
    // 着地は二度と鳴らなかった。この間に条件を満たした最初のステップで、1 回の
    // 接触（触れてから離れるまで = 通し番号）につき 1 回だけ発火する
    // （InstanceState::firedContacts）。minforce 0・向きの指定なしなら従来どおり
    // 触れた最初のステップで鳴る。
    constexpr double kCollisionEnterSeconds = 0.05;
    struct NewPair {
        int a = -1, b = -1;
        double force = 0.0;
        double nx = 0.0, ny = 0.0, nz = 0.0;  // a から b へ向く法線
        std::uint64_t episode = 0;            // 接触の通し番号
    };
    std::vector<NewPair> newPairs;
    if (wantContacts) {
        // physId -> オブジェクト番号。ボディは他にも居る（地面・静的メッシュ・
        // 作り直しで退場した旧ボディ）ので、生きている物だけを引く。
        std::map<std::size_t, int> byPhys;
        for (std::size_t i = 0; i < boxes_.size(); ++i) {
            if (boxes_[i].alive && boxes_[i].physId != GameObject::kInvalidId) {
                byPhys[boxes_[i].physId] = int(i);
            }
        }
        std::map<std::pair<int, int>, NewPair> now;
        // このステップの接触は updateContactStats(true) が取ってある（stepPhysics の直前の行）。
        for (const ContactInfo& c : stepContacts_) {
            int a = 0, b = 0;
            const auto ia = byPhys.find(c.a);
            const auto ib = byPhys.find(c.b);
            // テレインは地面（-1）と同じ扱い: 「地面に落ちた」を書いたイベントが
            // 起伏のある地面でも同じように鳴る。
            // テレインは自前の接触の相手のゴースト 1 個（isTerrainBody）。
            auto isGround = [this](std::size_t id) {
                return id == groundPhysId_ || isTerrainBody(id);
            };
            if (ia != byPhys.end()) a = ia->second;
            else if (isGround(c.a)) a = -1;
            else continue;  // 退場済みボディや静的メッシュは対象外
            if (ib != byPhys.end()) b = ib->second;
            else if (isGround(c.b)) b = -1;
            else continue;
            if (a == -1 && b == -1) continue;  // 床とテレイン（どちらも固定）
            NewPair np;
            np.a = a;
            np.b = b;
            np.force = c.force;
            np.nx = c.nx; np.ny = c.ny; np.nz = c.nz;
            if (a > b) {
                std::swap(np.a, np.b);
                np.nx = -np.nx; np.ny = -np.ny; np.nz = -np.nz;
            }
            auto& slot = now[{np.a, np.b}];
            if (slot.a == -1 && slot.b == -1 && slot.force == 0.0) slot = np;
            else if (np.force > slot.force) slot = np;
        }
        // 続いている接触は年齢を進め、新しい接触には通し番号を振る。最初のパスは
        // 今の接触を覚えるだけで発火させない（年齢を窓の外から始める）。シミュレート
        // 開始の時点で既に触れていたペア（積んである箱・地面の上の箱）まで「新しく
        // ぶつかった」ことになってしまうため。
        std::map<std::pair<int, int>, GraphRuntime::ContactEpisode> next;
        for (const auto& kv : now) {
            GraphRuntime::ContactEpisode e;
            const auto it = graphRt_.contacts.find(kv.first);
            if (it != graphRt_.contacts.end()) {
                e = it->second;
                e.age += dt;
            } else {
                e.id = ++graphRt_.contactSerial;
                e.age = graphRt_.contactsPrimed ? 0.0 : kCollisionEnterSeconds;
            }
            next[kv.first] = e;
            if (e.age < kCollisionEnterSeconds) {
                NewPair p = kv.second;
                p.episode = e.id;
                newPairs.push_back(p);
            }
        }
        graphRt_.contactsPrimed = true;
        graphRt_.contacts.swap(next);
        // 離れた接触の「鳴らし済み」の印を捨てる（覚え続けない）。
        std::set<std::uint64_t> active;
        for (const auto& c : graphRt_.contacts) active.insert(c.second.id);
        for (auto& st : graphRt_.state) {
            for (auto& kv : st.second.firedContacts) {
                for (auto it = kv.second.begin(); it != kv.second.end();) {
                    if (active.count(*it)) ++it;
                    else it = kv.second.erase(it);
                }
            }
        }
    }

    // 掴んでいるカメラぶん（カメラごとに違う物を掴める）。
    std::vector<PointerGrab> grabs;
    if (wantGrabs) {
        for (std::size_t c = 0; c < cameras_.size(); ++c) {
            PointerGrab g;
            // 掴めない物（<body grabbable="false">）は pick が選ばないが、一覧からの選択などで
            // 選ばれていても引かない。
            if (pointerGrab(c, g) && g.valid && g.index < boxes_.size() &&
                boxes_[g.index].desc.grabbable) {
                grabs.push_back(g);
            }
        }
        // XR の手（OpenXR のコントローラ。Scene::updateXrHands が目標を書く）。
        collectXrGrabs(grabs);
    }
    collectTouches();  // 触れた・離れた・なでた（SceneTouch.cpp）

    // ペア (a, b) がノードに合うか。対象は「番号を書いてあればそれ、無ければ
    // 付いている相手」。どちらも無い（ワールド付け）なら「どのオブジェクト
    // でも」。相手フィルタ（other）は対象でない側に掛かる。合ったときは
    // 対象側の番号を hit に返す（アクションへ渡す文脈になる）。
    // 加えて value = 最小接触力（0 = 問わない）、vec = 求める向き（対象から
    // 見て相手の側へ向く接触法線と 60° 以内。零 = 問わない）で絞る。
    auto collisionMatches = [](const ed::NodeDesc& n, int owner, const NewPair& p,
                               int& hit) {
        const int want = n.target >= 0 ? n.target : owner;
        if (n.value > 0.0 && p.force < n.value) return false;
        auto pairOk = [&n, want, &p](int self, int partner, double sx, double sy,
                                     double sz) {
            if (want >= 0 && self != want) return false;
            if (want < 0 && self < 0) return false;  // 地面は対象ではない
            if (n.other != -2 && partner != n.other) return false;
            const double len2 = n.vec.x * n.vec.x + n.vec.y * n.vec.y + n.vec.z * n.vec.z;
            if (len2 > 1e-12) {
                // (sx, sy, sz) = 対象から相手へ向く法線。
                const double dot = (n.vec.x * sx + n.vec.y * sy + n.vec.z * sz) /
                                   std::sqrt(len2);
                if (dot < 0.5) return false;  // cos 60°
            }
            return true;
        };
        if (pairOk(p.a, p.b, p.nx, p.ny, p.nz)) { hit = p.a; return true; }
        if (pairOk(p.b, p.a, -p.nx, -p.ny, -p.nz)) { hit = p.b; return true; }
        return false;
    };

    // 見ている人の目（OnNear。使うノードがあれば、最初の 1 つがこのステップの値を取る）。
    ViewPose viewer;
    bool viewerRead = false;

    // ---- 付いているアセットを 1 つずつ走らせる ----
    // 発火した文脈の入れ物（トリガーのノードごとに空にして使い回す）。
    std::vector<GraphContext> fires;
    for (auto& inst : graphRt_.instances) {
        const ed::EventAssetDesc& asset = graphRt_.assets[inst.asset];
        // 付け先が消えていたら（削除の直後など）このパスは飛ばす。
        if (inst.owner >= 0 &&
            (std::size_t(inst.owner) >= boxes_.size() ||
             !boxes_[std::size_t(inst.owner)].alive)) {
            continue;
        }
        // 実行状態は（アセット名, owner）で引く。引いた先は実体に覚えておく（毎ステップ
        // 文字列のキーを組んで引き直さない）。map の要素は足しても動かず、state を空に
        // するのは resetGraphRuntime だけ（instances も一緒に空にする）。instances を
        // 作り直せば覚えも消える = 古い先を指したままにならない。
        if (!inst.state) inst.state = &graphRt_.state[{asset.name, inst.owner}];
        GraphRuntime::InstanceState& st = *inst.state;

        for (const auto& n : asset.nodes) {
            if (!ed::nodeIsTrigger(n.kind)) continue;
            // 1 回のステップで複数の文脈が立つことがある（2 台のカメラが
            // 別々の物を掴んでいる・複数のペアが同時に当たった）。
            fires.clear();
            GraphContext base;
            base.self = inst.owner;
            switch (n.kind) {
                case ed::NodeKind::OnSimStart:
                    if (!graphRt_.startFired) fires.push_back(base);
                    break;
                case ed::NodeKind::OnUpdate:
                    base.continuous = true;
                    base.amount = stepInput_.wallDt;
                    fires.push_back(base);  // 毎ステップ（文脈は付け先だけ）
                    break;
                case ed::NodeKind::OnTimer: {
                    double& t = st.timers[n.id];
                    t += dt;
                    if (t >= n.seconds) {
                        // 溜まっていても 1 回だけ（重いフレームの後に
                        // 連射しない）。
                        t = std::fmod(t, n.seconds);
                        fires.push_back(base);
                    }
                    break;
                }
                case ed::NodeKind::OnGrab:
                    for (const auto& g : grabs) {
                        // 受ける入力の種類（空 = どれでも）。pickup と pickup_touch が同じ
                        // 掴みを二重に引かないように。
                        const ed::GrabSource src = g.hand    ? ed::GrabSource::Hand
                                                   : g.touch ? ed::GrabSource::Touch
                                                             : ed::GrabSource::Mouse;
                        if (!ed::grabSourceMatches(n.text, src)) continue;
                        const int want = n.target >= 0 ? n.target : inst.owner;
                        if (want >= 0 && g.index != std::size_t(want)) continue;
                        GraphContext c = base;
                        c.object = int(g.index);
                        c.camera = g.camera;
                        c.hasPoint = true;
                        c.px = g.tgtX;
                        c.py = g.tgtY;
                        c.pz = g.tgtZ;
                        c.hand = g.hand;
                        c.qw = g.qw;
                        c.qx = g.qx;
                        c.qy = g.qy;
                        c.qz = g.qz;
                        c.hvx = g.hvx;
                        c.hvy = g.hvy;
                        c.hvz = g.hvz;
                        c.hwx = g.hwx;
                        c.hwy = g.hwy;
                        c.hwz = g.hwz;
                        fires.push_back(c);
                    }
                    break;
                case ed::NodeKind::OnCollision:
                    for (const auto& p : newPairs) {
                        int hit = -1;
                        if (!collisionMatches(n, inst.owner, p, hit)) continue;
                        // 1 回の接触で 1 回だけ（触れてからの窓の間に何度条件を満たしても）。
                        if (!st.firedContacts[n.id].insert(p.episode).second) continue;
                        GraphContext c = base;
                        c.object = hit;
                        fires.push_back(c);
                    }
                    break;
                case ed::NodeKind::OnJointBreak:
                    // このステップで外れたジョイント。target = -1 はどれでも。
                    // 文脈の物はジョイントの A 側（地面なら B 側）。
                    for (const int jointIndex : graphRt_.brokenJoints) {
                        if (n.target >= 0 && n.target != jointIndex) continue;
                        GraphContext c = base;
                        const auto joints = editor_.joints();
                        if (jointIndex >= 0 && std::size_t(jointIndex) < joints.size()) {
                            const ed::JointDesc& jd = joints[std::size_t(jointIndex)];
                            c.object = jd.bodyA >= 0 ? jd.bodyA : jd.bodyB;
                        }
                        fires.push_back(c);
                    }
                    break;
                case ed::NodeKind::OnMessage:
                    // element = 受ける名前（空 = どの名前でも）。届いた数だけ発火する。
                    for (const std::string& m : graphRt_.messages) {
                        if (!n.element.empty() && n.element != m) continue;
                        fires.push_back(base);
                    }
                    break;
                case ed::NodeKind::OnTouch:
                    for (const GraphRuntime::TouchEvent& t : graphRt_.touchEvents) {
                        const int want = n.target >= 0 ? n.target : inst.owner;
                        if (want >= 0 && t.object != want) continue;
                        if (n.prop != ed::touchGestureName(t.gesture)) continue;
                        if (!ed::grabSourceMatches(n.text, t.source)) continue;
                        // なでた長さが、ノードの長さの倍数をまたいだとき。
                        if (t.gesture == ed::TouchGesture::Stroke &&
                            std::floor(t.after / n.value) <= std::floor(t.before / n.value)) {
                            continue;
                        }
                        GraphContext c = base;
                        c.object = t.object;
                        c.camera = t.camera;
                        fires.push_back(c);
                    }
                    break;
                case ed::NodeKind::OnNear: {
                    if (!viewerRead) viewPose(viewerCamera(), viewer);
                    viewerRead = true;
                    const auto look = [&](std::size_t i) {
                        const std::pair<int, int> key(n.id, int(i));
                        if (i >= boxes_.size() || !boxes_[i].alive ||
                            boxes_[i].physId == GameObject::kInvalidId) {
                            st.near.erase(key);
                            return;
                        }
                        const BodyTransform t = physics_.bodyTransform(boxes_[i].physId);
                        const bool was = st.near.count(key) > 0;
                        const double limit = n.value * (was ? ed::kNearLeaveRatio : 1.0);
                        const bool is =
                            std::hypot(t.px - viewer.pos[0], t.pz - viewer.pos[2]) <= limit;
                        if (is == was) return;
                        if (is) st.near.insert(key);
                        else st.near.erase(key);
                        if (is != (n.prop == "enter")) return;
                        GraphContext c = base;
                        c.object = int(i);
                        c.camera = viewerCamera();
                        fires.push_back(c);
                    };
                    const int want = n.target >= 0 ? n.target : inst.owner;
                    if (want >= 0) {
                        look(std::size_t(want));
                    } else {
                        for (std::size_t i = 0; i < boxes_.size(); ++i) look(i);
                    }
                    break;
                }
                case ed::NodeKind::OnKey:
                case ed::NodeKind::OnPad:
                case ed::NodeKind::OnHand:
                    collectInputTriggers(n, base, stepInput_, fires);  // SceneInput.cpp
                    break;
                case ed::NodeKind::OnAnimEnd:
                    for (const auto& end : graphRt_.motionEnds) {
                        if (!motionEndMatches(n, inst.owner, end.first, end.second)) continue;
                        GraphContext c = base;
                        c.object = end.first;
                        fires.push_back(c);
                    }
                    break;
                default:
                    collectUiTriggers(n, base, fires);  // UI のトリガー（SceneUiEvents.cpp）
                    break;  // アクションは自分からは発火しない
            }
            if (fires.empty()) continue;

            // 発火バッジは「このステップで動いた」の 1 回ぶん（文脈の数だけ
            // 数えると、掴んでいるあいだ 2 倍速で増えて読みにくい）。
            editor_.noteNodeFired(asset.name, n.id);
            for (const auto& w : asset.wires) {
                if (w.from != n.id) continue;
                for (const auto& an : asset.nodes) {
                    if (an.id != w.to) continue;
                    // 入力から計算式へ送るぶんは、このステップの頭で済ませた（runInputVars）。
                    if (an.kind == ed::NodeKind::SetVar && ed::nodeIsButton(n.kind)) break;
                    editor_.noteNodeFired(asset.name, an.id);
                    for (const auto& ctx : fires) runGraphAction(an, ctx, dt);
                    break;
                }
            }
        }
    }
    graphRt_.startFired = true;
    graphRt_.brokenJoints.clear();  // 破断は 1 ステップだけのイベント
    finishMotionStep(simClock_ + dt);
    publishCameraRigs();
}

// ---- マウスの入力のトリガー（INPUT スレッド）-----------------------------------
// OnMouseDrag / OnWheel は物理のステップではなく、入力が届いたその場で評価する（一時停止中も
// カメラを動かせる・遅れが組み込みの操作と同じ）。そのため一覧は graphRt_（PHYSICS 専用）とは
// 別の写し inputGraph_ を持つ。繋いだ先で動くのは入力の量でカメラを動かすアクションだけ
// （他のアクションは物理の状態を触るので PHYSICS スレッドでしか動かせない）。
bool Scene::runInputEvents(std::size_t camIndex, const InputEvent& ev) {
    std::lock_guard<std::mutex> lk(inputGraph_.mutex);
    const std::uint64_t v = editor_.graphVersion();
    if (v != inputGraph_.version) {
        inputGraph_.version = v;
        inputGraph_.assets = editor_.eventAssets();
        inputGraph_.instances.clear();
        auto findAsset = [this](const std::string& name) {
            for (std::size_t i = 0; i < inputGraph_.assets.size(); ++i) {
                if (inputGraph_.assets[i].name == name) return i;
            }
            return inputGraph_.assets.size();
        };
        for (const auto& name : editor_.worldEvents()) {
            const std::size_t a = findAsset(name);
            if (a < inputGraph_.assets.size()) inputGraph_.instances.push_back({a, -1});
        }
        // オブジェクトに付いたぶん（一覧の構造を読むのでロック。ロックは editor の後に
        // 取らない = eventAssets / worldEvents を読み終えてから）。
        std::lock_guard<std::mutex> ol(objectsMutex_);
        for (std::size_t i = 0; i < boxes_.size(); ++i) {
            if (!boxes_[i].alive) continue;
            for (const auto& name : boxes_[i].desc.events) {
                const std::size_t a = findAsset(name);
                if (a < inputGraph_.assets.size()) {
                    inputGraph_.instances.push_back({a, int(i)});
                }
            }
        }
    }

    bool fired = false;
    for (const auto& inst : inputGraph_.instances) {
        const ed::EventAssetDesc& asset = inputGraph_.assets[inst.asset];
        for (const auto& n : asset.nodes) {
            if (!ed::nodeIsInput(n.kind)) continue;
            if (ev.wheel != (n.kind == ed::NodeKind::OnWheel)) continue;
            if (n.kind == ed::NodeKind::OnMouseDrag) {
                const int want = ed::inputButtonFromName(n.element);
                if (want >= 0 && want != ev.button) continue;
            }
            if (!ed::inputKeysHeld(n.text, ev.ctrl, ev.shift, ev.alt)) continue;
            fired = true;
            editor_.noteNodeFired(asset.name, n.id);
            for (const auto& w : asset.wires) {
                if (w.from != n.id) continue;
                for (const auto& an : asset.nodes) {
                    if (an.id != w.to) continue;
                    if (!ed::nodeIsCameraInput(an.kind)) break;  // INPUT では動かせない
                    const std::size_t c =
                        an.target >= 0 ? std::size_t(an.target) : camIndex;
                    if (c >= cameras_.size()) break;
                    editor_.noteNodeFired(asset.name, an.id);
                    const double k = an.value != 0.0 ? an.value : 1.0;
                    CameraObject& cam = camera(c);
                    switch (an.kind) {
                        case ed::NodeKind::CameraRotate:
                            cam.orbit(-ev.dx * ed::kInputRotateRadPerPx * k,
                                      ev.dy * ed::kInputRotateRadPerPx * k);
                            break;
                        case ed::NodeKind::CameraPan:
                            cam.pan(ev.dx * k, ev.dy * k);
                            break;
                        case ed::NodeKind::CameraZoom:
                            // 縦の移動量を刻み数に直す（ホイールは 1 刻み = kWheelPxPerNotch）。
                            // エディタの組み込みの操作と同じ前進（dolly）= 寄っても鈍くならない。
                            cam.dolly(ev.dy / kWheelPxPerNotch * ed::kInputZoomPerNotch * k);
                            break;
                        default:
                            break;
                    }
                    break;
                }
            }
        }
    }
    return fired;
}

void Scene::publishCameraRigs() {
    std::lock_guard<std::mutex> lk(poseMutex_);
    cameraRigs_ = graphRt_.rigs;
}

void Scene::runGraphAction(const ed::NodeDesc& n, const GraphContext& ctx,
                           double dt) {
    // オブジェクトを対象にするアクションの相手。番号 → トリガーが渡した物 →
    // 付いている相手、の順で決まる（graphTarget）。
    const int obj = graphTarget(n, ctx);
    auto objectAlive = [this](int index) {
        return index >= 0 && std::size_t(index) < boxes_.size() &&
               boxes_[std::size_t(index)].alive;
    };

    switch (n.kind) {
        case ed::NodeKind::SetColor: {
            if (!objectAlive(obj)) return;
            // 実行時の上書きだけ。desc.color（設計値）は触らない - 停止で
            // resetGraphRuntime が元の色へ戻す。glTF インスタンス描画の
            // オブジェクトには効かない（個別のベース色を持てないため）。
            std::lock_guard<std::mutex> lk(objectsMutex_);
            GameObject& o = boxes_[std::size_t(obj)];
            o.runtimeColor = n.color;
            o.hasRuntimeColor = true;
            o.colorDirty = true;
            return;
        }
        case ed::NodeKind::ApplyImpulse: {
            if (!objectAlive(obj) || dt <= 0.0) return;
            const GameObject& o = boxes_[std::size_t(obj)];
            if (o.physId == GameObject::kInvalidId) return;
            // applyForce は v += F*dt/m なので、F = m*Δv/dt でちょうど vec
            // ぶん速度が変わる（レート非依存）。
            const double m = physics_.bodyMass(o.physId);
            if (m <= 0.0) return;
            physics_.applyForce(
                o.physId,
                chrono::ChVector3d(n.vec.x * m / dt, n.vec.y * m / dt,
                                   n.vec.z * m / dt),
                dt);
            return;
        }
        case ed::NodeKind::SetFixed: {
            if (!objectAlive(obj)) return;
            const GameObject& o = boxes_[std::size_t(obj)];
            if (o.physId == GameObject::kInvalidId) return;
            physics_.setBodyFixed(o.physId, n.value != 0.0);
            // 設計値（desc.fixed）は変えない。停止時に戻す対象として記録。
            graphRt_.fixedTouched.insert(std::size_t(obj));
            return;
        }
        case ed::NodeKind::GrabPull: {
            // マウスで掴んでいる物をカーソルへ引き寄せる。文脈にカーソルの
            // 点が無い（onGrab 以外から繋がれた）ときは何もしない。
            if (!ctx.hasPoint || !objectAlive(obj) || dt <= 0.0) return;
            const GameObject& o = boxes_[std::size_t(obj)];
            if (o.physId == GameObject::kInvalidId) return;
            // 固定の物（台・土台）は引っぱらない。力を掛けても動かないし、
            // 引っぱり線だけ出るのも紛らわしい（設計値ではなく実体を見る =
            // イベントの SetFixed で走行中に固定された物も含む）。
            if (physics_.bodyFixed(o.physId)) return;
            const double mass = physics_.bodyMass(o.physId);
            if (mass <= 0.0) return;

            if (ctx.hand) {
                pullToHand(n, ctx, std::size_t(obj), mass, dt);
                return;
            }

            // サーボ: F = m * (kp*e - kd*v)、加速度は上限で頭打ち。毎ステップ
            // 掛けるからこそ追従する（1 発の力積では摩擦ですぐ死ぬ）。ばね
            // 定数は BoxController の設定（SceneConfig.h）で、ノードの value は
            // その倍率。
            const BoxController::Config& cfg =
                controllers_[ctx.camera < controllers_.size() ? ctx.camera : 0]
                    ->config();
            const double gain = n.value > 0.0 ? n.value : 1.0;
            const BodyTransform tr = physics_.bodyTransform(o.physId);
            const scenemath::Vec3 objPos(tr.px, tr.py, tr.pz);
            const scenemath::Vec3 target(ctx.px, ctx.py, ctx.pz);
            const chrono::ChVector3d cv = physics_.bodyVelocity(o.physId);
            const scenemath::Vec3 vel(cv.x(), cv.y(), cv.z());
            scenemath::Vec3 accel = cfg.stiffness * gain * (target - objPos) -
                                    cfg.damping * vel;
            const double a = accel.norm();
            const double maxA = cfg.maxAcceleration * gain;
            if (a > maxA) accel *= maxA / a;
            const scenemath::Vec3 force = accel * mass;
            physics_.applyForce(
                o.physId,
                chrono::ChVector3d(force.x(), force.y(), force.z()), dt);

            // 引っぱり線（物 → カーソルの点）。シーンの中の線なので、どの
            // カメラから見ても同じフレームに乗る。
            setGrabLine(ctx.camera, true, objPos.x(), objPos.y(), objPos.z(),
                        target.x(), target.y(), target.z());
            return;
        }
        case ed::NodeKind::SetLightColor:
        case ed::NodeKind::SetLightIntensity: {
            // ライトとカメラは「付いている相手」を持たない（付け先は
            // オブジェクトかワールドだけ）ので、番号は必ず明示させる。
            if (n.target < 0 || std::size_t(n.target) >= lights_.size() ||
                !lights_[std::size_t(n.target)].alive) {
                return;
            }
            std::lock_guard<std::mutex> lk(objectsMutex_);
            LightItem& l = lights_[std::size_t(n.target)];
            if (n.kind == ed::NodeKind::SetLightColor) {
                l.runtimeColor = n.color;
                l.hasRuntimeColor = true;
            } else {
                l.runtimeIntensity = n.value;
                l.hasRuntimeIntensity = true;
            }
            l.stateDirty = true;
            return;
        }
        case ed::NodeKind::PlayAudio:
        case ed::NodeKind::StopAudio: {
            // 音を作るのはサーバーの音声のスレッド（audio/AudioMixer）。ここは「鳴らせ /
            // 止めろ」の回数と時刻を数えるだけ（SceneAudio.cpp）。相手は他のオブジェクトの
            // アクションと同じ決まり。名前（element）があれば、その名前の音源（相手か
            // ワールドに付いた物）。時刻はこのステップの終わり（step の後に走るので、
            // simClock_ はまだ進めていない）。
            audioPlayOn(objectAlive(obj) ? obj : -1, n.element,
                        n.kind == ed::NodeKind::PlayAudio, simClock_ + dt);
            return;
        }
        case ed::NodeKind::PlayAnim:
            // 発火したステップの時刻（このステップの終わり）をクリップの 0 秒にする。
            if (objectAlive(obj)) playMotion(n, obj, simClock_ + dt);
            return;
        case ed::NodeKind::SetVelocity: {
            if (!objectAlive(obj)) return;
            const GameObject& o = boxes_[std::size_t(obj)];
            if (o.physId == GameObject::kInvalidId) return;
            // value != 0 なら今の速度に足す、0 なら上書き。角速度は保つ。
            chrono::ChVector3d v(n.vec.x, n.vec.y, n.vec.z);
            if (n.value != 0.0) v += physics_.bodyVelocity(o.physId);
            physics_.setBodyVelocity(o.physId, v, physics_.bodyAngularVelocity(o.physId));
            return;
        }
        case ed::NodeKind::SetMotor: {
            // ジョイントは番号で明示する（付け先になれない）。文書の単位
            // （回転モータは度）で書かれた目標値を物理の単位へ直して渡す。
            if (n.target < 0 || std::size_t(n.target) >= jointPhysIds_.size()) return;
            const std::size_t phys = jointPhysIds_[std::size_t(n.target)];
            if (phys == PhysicsWorld::kInvalidJoint) return;
            const auto joints = editor_.joints();
            if (std::size_t(n.target) >= joints.size()) return;
            physics_.setJointMotorTarget(
                phys, motorTargetToPhysics(joints[std::size_t(n.target)], n.value));
            return;
        }
        case ed::NodeKind::CameraLookAt:
        case ed::NodeKind::CameraBehind:
        case ed::NodeKind::CameraOrbit: {
            // カメラは番号で明示する（付け先になれない）。ここではそのステップ
            // の「注文」を書くだけで、カメラを動かすのは RENDER スレッド
            // （updateCameraRigs、描画と同じ補間した姿勢から）。
            if (n.target < 0 || std::size_t(n.target) >= cameras_.size() ||
                !cameraActive(std::size_t(n.target))) {
                return;
            }
            if (graphRt_.rigs.size() < cameras_.size()) {
                graphRt_.rigs.resize(cameras_.size());
            }
            CameraRig& rig = graphRt_.rigs[std::size_t(n.target)];
            const double now = wizengine::steadyNowSeconds();
            // 相手は other。書いていなければ文脈の物（触れた物・掴んだ物、
            // または付いている相手 = 車に付けたアセットならその車）。
            const int who = n.other >= 0 ? n.other
                                         : (ctx.object >= 0 ? ctx.object : ctx.self);
            if (n.kind == ed::NodeKind::CameraLookAt) {
                if (!objectAlive(who)) return;
                rig.lookObject = who;
                rig.lookHeight = n.value;
                rig.lookStamp = now;
            } else if (n.kind == ed::NodeKind::CameraBehind) {
                if (!objectAlive(who)) return;
                rig.behindObject = who;
                rig.behindSmooth = n.seconds;
                rig.behindAngleDeg = n.value;
                rig.behindStamp = now;
            } else {
                rig.distance = n.vec.x;
                rig.elevationDeg = n.vec.y;
                rig.orbitStamp = now;
            }
            return;
        }
        case ed::NodeKind::RunCommand:
            if (!n.element.empty()) {
                for (auto& c : components_) c->onEventCommand(*this, n.element);
            }
            return;
        case ed::NodeKind::SetVar:
            sendVar(n, ctx);
            return;
        case ed::NodeKind::LoadScene: {
            // 頼むだけ。読み込みはこのステップのイベントを全部終えてから（stepPhysics の
            // 終わり = startSceneSwitch）。同じステップに何度来ても最後の 1 つ。
            SceneFadeSpec fade;
            fade.on = n.value != 0.0;
            fade.seconds = n.seconds;
            fade.r = n.color.r;
            fade.g = n.color.g;
            fade.b = n.color.b;
            requestSceneSwitch(n.element, fade);
            return;
        }
        case ed::NodeKind::AppControl:
            runAppControl(n, ctx);
            return;
        case ed::NodeKind::CameraRotate:
        case ed::NodeKind::CameraPan:
        case ed::NodeKind::CameraZoom:
            runCameraStep(n, ctx);
            return;
        case ed::NodeKind::XrRecenter:
            requestHmdRecenter();  // 合わせるのは OpenXR のループ（次に描くフレーム）
            return;
        default:
            runUiAction(n, ctx);  // UI のアクション（SceneUiEvents.cpp）
            return;  // トリガーに in は無い（EditorState が張らせない）
    }
}

void Scene::collectMessages() {
    // 送ったときと今でモードの世代が違う（エディタへ戻った・もう一度始めた）物は捨てる。
    std::vector<PostedMessage> taken;
    {
        std::lock_guard<std::mutex> lk(postMutex_);
        taken.swap(postedMessages_);
    }
    graphRt_.messages.clear();
    const std::uint64_t epoch = editor_.modeEpoch();
    for (auto& m : taken) {
        if (m.modeEpoch == epoch) graphRt_.messages.push_back(std::move(m.name));
    }
}

void Scene::resetGraphRuntime() {
    for (auto& c : components_) c->onEventReset();
    graphRt_.version = ~std::uint64_t(0);  // 次のステップで取り込み直す
    graphRt_.messages.clear();
    {
        // Reset をまたいだメッセージは届けない（モードの世代は Reset では進まない）。
        std::lock_guard<std::mutex> lk(postMutex_);
        postedMessages_.clear();
    }
    graphRt_.assets.clear();
    graphRt_.instances.clear();  // 実体が覚えている state の先もここで消える
    graphRt_.wantContacts = false;
    graphRt_.wantGrabs = false;
    graphRt_.wantTouches = false;
    touchWanted_.store(false);
    clearTouches();
    graphRt_.state.clear();
    graphRt_.whileVars.clear();
    graphRt_.startFired = false;
    graphRt_.contacts.clear();
    graphRt_.contactsPrimed = false;
    editor_.clearNodeFireCounts();
    clearGrabLines();
    // カメラの注文も捨て、RENDER スレッドに掛かる前の視点へ戻させる。
    graphRt_.rigs.clear();
    {
        std::lock_guard<std::mutex> lk(poseMutex_);
        cameraRigs_.clear();
        ++rigGeneration_;
    }
    // UI の実行時の状態（ボタンの上・押下と、まだ取り出していないクリック・ノードの上書き）も
    // 捨てる。
    ui_.resetRuntime();
    graphRt_.ui = {};

    // SetFixed / scene:freeze が触ったオブジェクトだけ設計値の固定状態へ戻す。
    for (const std::size_t i : graphRt_.fixedTouched) {
        if (i < boxes_.size() && boxes_[i].alive &&
            boxes_[i].physId != GameObject::kInvalidId) {
            physics_.setBodyFixed(boxes_[i].physId, boxes_[i].desc.fixed);
        }
    }
    graphRt_.fixedTouched.clear();
    graphRt_.motions.clear();
    graphRt_.motionEnds.clear();
    graphRt_.motionWarned.clear();

    // 色・ライト・モーションの実行時上書きを捨て、dirty で実体へ設計値を再送させる。
    std::lock_guard<std::mutex> lk(objectsMutex_);
    for (auto& o : boxes_) {
        o.motions.clear();
        if (o.hasRuntimeColor) {
            o.hasRuntimeColor = false;
            o.colorDirty = true;
        }
    }
    for (auto& l : lights_) {
        if (l.hasRuntimeColor || l.hasRuntimeIntensity) {
            l.hasRuntimeColor = false;
            l.hasRuntimeIntensity = false;
            l.stateDirty = true;
        }
    }
}

void Scene::pruneJointNodes(int removedIndex) {
    // そのジョイントを指すノードは消し、後ろの番号を指すノードは 1 つ前へ
    // （ジョイントの一覧は詰めるので、番号がずれる）。-1（どれでも）は触らない。
    for (const auto& asset : editor_.eventAssets()) {
        for (const auto& n : asset.nodes) {
            if (ed::nodeTargetKind(n.kind) != ed::NodeTargetKind::Joint) continue;
            if (n.target == removedIndex) {
                editor_.removeGraphNode(asset.name, n.id);
            } else if (n.target > removedIndex) {
                editor_.updateGraphNode(asset.name, n.id, {{"target", n.target - 1}});
            }
        }
    }
}

void Scene::pruneGraphForRemoved(ed::NodeTargetKind kind, int index) {
    // 対象そのものが消えたノードは削除（ワイヤーは removeGraphNode が一緒に
    // 落とす）。OnCollision の相手フィルタだけが消えた場合は「何でも」(-2) に
    // 戻して生かす。残すと「対象が無い」まま黙って動かないだけになる - 消えた
    // ことが見えるほうがよい、というジョイントと同じ判断。
    //
    // 番号を書いていないノード（target = -1 = 付いている相手）は触らない:
    // 付け先が消えたのならアセットの実体ごと居なくなるだけで、アセット自体は
    // 他の相手にも付けられる部品として残る。
    for (const auto& asset : editor_.eventAssets()) {
        for (const auto& n : asset.nodes) {
            const bool targetGone =
                ed::nodeTargetKind(n.kind) == kind && n.target == index;
            const bool otherGone = kind == ed::NodeTargetKind::Object &&
                                   ed::nodeOtherIsObject(n.kind) &&
                                   n.other == index;
            if (targetGone) {
                editor_.removeGraphNode(asset.name, n.id);
            } else if (otherGone) {
                if (n.kind == ed::NodeKind::OnCollision) {
                    editor_.updateGraphNode(asset.name, n.id, {{"other", -2}});
                } else {
                    // 注視先の無い LookAt は「文脈の物を見る」に落とす
                    // （番号を書かない = 触れた物 / 掴んだ物）。
                    editor_.updateGraphNode(asset.name, n.id, {{"other", -1}});
                }
            }
        }
    }
}

// ---- イベントライブラリ（共通化したイベント）--------------------------------
// 中身は assets/events/<名前>.xml。シーンの XML は <event name file/> の参照だけを
// 書き、読込で中身をここから入れる（loadDocument）。編集は今のシーンの中で
// 行い、シーンの保存で変更のあるものだけファイルへ書く（.terrain と同じ流儀）。
// 同じファイルを参照する全シーンが同じスクリプトになる。

bool Scene::readSharedEvent(ed::EventAssetDesc& asset, std::string& reason) {
    asset.nodes.clear();
    asset.wires.clear();
    std::string text;
    if (!wizengine::sharedasset::readAssetText(asset.file, text, reason)) return false;
    ed::EventAssetDesc got;
    std::string error;
    std::vector<std::string> warnings;
    if (!ed::parseEventAssetXml(text, got, error, &warnings)) {
        reason = asset.file + ": " + error;
        return false;
    }
    for (const auto& w : warnings) LOGW("scene", "event file '%s': %s", asset.file.c_str(), w.c_str());
    if (!got.name.empty() && got.name != asset.name) {
        // 参照名はシーンの側が正（付け先がこの名前で指している）。
        LOGW("scene", "event file '%s' is named '%s' - using it as '%s'", asset.file.c_str(),
             got.name.c_str(), asset.name.c_str());
    }
    asset.nodes = std::move(got.nodes);
    asset.wires = std::move(got.wires);
    return true;
}

bool Scene::writeSharedEvent(const ed::EventAssetDesc& asset, std::string& reason) {
    return wizengine::sharedasset::writeAssetText(asset.file, ed::eventAssetToXmlText(asset),
                                                  reason);
}

bool Scene::saveSharedEvents(const ed::SceneDocument& doc, std::string& written,
                             std::string& reason) {
    written.clear();
    bool any = false;
    for (const auto& a : doc.eventAssets) {
        if (a.file.empty() || !editor_.eventAssetDirty(a.name)) continue;
        // 文書の側（保存で番号を詰めた後）の中身を書く = シーンの XML と同じ番号。
        if (!writeSharedEvent(a, reason)) return false;
        editor_.clearEventAssetDirty(a.name);
        written += (written.empty() ? "" : " ") + a.name;
        any = true;
    }
    if (any) editor_.refreshEventLibrary();
    return true;
}

namespace {
// 番号で対象を指すノード（オブジェクト / ライト / ジョイント / Canvas）があるか。
// 共通化すると、他のシーンでは同じ番号が別の物を指す。
bool hasNumberedTargets(const ed::EventAssetDesc& a) {
    for (const auto& n : a.nodes) {
        const ed::NodeTargetKind tk = ed::nodeTargetKind(n.kind);
        if ((tk == ed::NodeTargetKind::Object || tk == ed::NodeTargetKind::Light ||
             tk == ed::NodeTargetKind::Joint || tk == ed::NodeTargetKind::Canvas) &&
            n.target >= 0) {
            return true;
        }
        if (ed::nodeOtherIsObject(n.kind) && n.other >= 0) return true;
    }
    return false;
}
}  // namespace

bool Scene::applySharedEventOp(const EditorState::Op& op) {
    const nlohmann::json& a = op.args;
    const std::string name = ed::sanitizeEventName(ed::jsonString(a, "name", ""));
    const auto findAsset = [this](const std::string& n, ed::EventAssetDesc& out) {
        for (const auto& e : editor_.eventAssets()) {
            if (e.name == n) {
                out = e;
                return true;
            }
        }
        return false;
    };

    if (op.kind == "event.refresh") {
        editor_.refreshLibraries();  // ブラウザのタブに戻ったとき。ステータスは変えない
        return true;
    }

    // 共通化: 今のシーンのイベントをライブラリへ書き、以後は参照にする。
    if (op.kind == "event.share") {
        ed::EventAssetDesc asset;
        if (name.empty() || !findAsset(name, asset)) return true;
        if (!asset.file.empty()) {
            editor_.setStatus("イベント " + name + " は共通化済みです");
            return true;
        }
        asset.file = EditorState::eventLibraryFile(name);
        // 同じ名前がライブラリにあれば、上書きの確認（overwrite）が付いたときだけ。
        if (wizengine::sharedasset::libraryFileExists(asset.file) && !ed::jsonBool(a, "overwrite", false)) {
            editor_.setStatus("ライブラリに同じ名前のイベント " + name +
                              " があります（もう一度選ぶと上書きを確認します）");
            return true;
        }
        std::string reason;
        if (!writeSharedEvent(asset, reason)) {
            LOGW("scene", "event share '%s': %s", name.c_str(), reason.c_str());
            editor_.setStatus("イベントを共通化できません（コンソール参照）");
            return true;
        }
        editor_.setEventAssetFile(name, asset.file);
        editor_.refreshEventLibrary();
        editor_.setStatus("イベント " + name + " を共通化しました（" + asset.file + "）" +
                          (hasNumberedTargets(asset)
                               ? "。番号で対象を指すノードは、他のシーンでは別の物を指します"
                               : std::string()));
        return true;
    }

    // このシーン専用に戻す: 中身はそのまま、次の保存でシーンの XML に埋まる。
    // ライブラリのファイルは消さない（他のシーンが使っているかもしれない）。
    if (op.kind == "event.unshare") {
        ed::EventAssetDesc asset;
        if (name.empty() || !findAsset(name, asset) || asset.file.empty()) return true;
        editor_.setEventAssetFile(name, "");
        editor_.setStatus("イベント " + name +
                          " をこのシーン専用にしました（保存でシーンに埋め込みます。"
                          "ライブラリのファイルは残ります）");
        return true;
    }

    // ライブラリのイベントを今のシーンへ読み込む（共通化したまま = 参照）。
    if (op.kind == "event.import") {
        if (name.empty()) return true;
        ed::EventAssetDesc existing;
        if (findAsset(name, existing)) {
            editor_.setStatus("このシーンには既にイベント " + name + " があります");
            return true;
        }
        ed::EventAssetDesc asset;
        asset.name = name;
        asset.file = EditorState::eventLibraryFile(name);
        std::string reason;
        if (!readSharedEvent(asset, reason)) {
            LOGW("scene", "event import '%s': %s", name.c_str(), reason.c_str());
            editor_.setStatus("イベント " + name + " を読み込めません（コンソール参照）");
            editor_.refreshEventLibrary();
            return true;
        }
        editor_.addEventAsset(std::move(asset));
        editor_.setStatus("イベント " + name + " をライブラリから読み込みました（付けると動きます）");
        return true;
    }

    // ライブラリのファイルをごみ箱へ。今のシーンが参照しているものは消さない
    // （参照が宙に浮く）。他のシーンが使っているかは分からないので、それは
    // 読込時の「読めません」で分かる（ファイルを戻せば直る）。
    if (op.kind == "event.libdelete") {
        if (editor_.mode() == ed::AppMode::Simulate) {
            editor_.setStatus("ライブラリからの削除はエディタモードでだけできます");
            return true;
        }
        const std::string file = EditorState::eventLibraryFile(name);
        if (file.empty()) return true;
        for (const auto& e : editor_.eventAssets()) {
            if (e.file == file) {
                editor_.setStatus("このシーンが使っているイベントは削除できません（専用にするか"
                                  "外してから）");
                return true;
            }
        }
        std::string reason;
        if (!wizengine::sharedasset::trashLibraryFile(file, reason)) {
            LOGW("scene", "event library delete '%s': %s", name.c_str(), reason.c_str());
            editor_.setStatus("イベント " + name + " をごみ箱へ移せません（コンソール参照）");
        } else {
            LOGI("scene", "event '%s' moved to the trash", name.c_str());
            editor_.setStatus("ライブラリのイベント " + name + " をごみ箱へ移しました");
        }
        editor_.refreshEventLibrary();
        return true;
    }
    return false;
}

// ---- XR の手の掴み（grabPull の手の版。PHYSICS スレッド）---------------------------
// マウスの引き寄せ（奥行きの平面の上でカーソルへ）と違い、手は 3 次元で速く動き、物を
// 持ったまま回す。そこで
//   * 位置: 硬めのサーボ F = m (kp e + kd (v_手 − v)) に重力ぶんを足す（持った物が
//     手の下に垂れない）。速度の差で減衰させるので、振った手に遅れずに付いてくる =
//     離せば手の速さで飛ぶ（投げられる）。
//   * 向き: 手が求める向きとのずれ（軸 × 角）から角速度を直接書く（+ 手の角速度）。
//     PhysicsWorld にトルクの口が無く、慣性も要らない。ソフトボディは粒子の集まりで
//     角速度を書けないので位置だけ。
// ノードの value（強さの倍率）は kp と角速度の利得に掛ける（kd は √倍 = 減衰比を保つ）。
void Scene::pullToHand(const ed::NodeDesc& n, const GraphContext& ctx, std::size_t obj,
                       double mass, double dt) {
    constexpr double kStiffness = 300.0;    // 1/s²
    constexpr double kDamping = 35.0;       // 1/s（kp 300 でほぼ臨界減衰）
    constexpr double kMaxAccel = 250.0;     // m/s²（壁に押し付けても吹き飛ばさない上限）
    constexpr double kRotGain = 18.0;       // 1/s（角のずれ → 角速度）
    constexpr double kMaxAngular = 30.0;    // rad/s
    const GameObject& o = boxes_[obj];
    const double gain = n.value > 0.0 ? n.value : 1.0;
    const BodyTransform tr = physics_.bodyTransform(o.physId);
    const chrono::ChVector3d cv = physics_.bodyVelocity(o.physId);

    // 向き（先に書く: applyForce は速度を足すので、後で速度を書くと力が消える）。
    if (!o.lattice) {
        const scenemath::Quat qo(tr.qw, tr.qx, tr.qy, tr.qz);
        const scenemath::Quat qt(ctx.qw, ctx.qx, ctx.qy, ctx.qz);
        scenemath::Quat e = qt.normalized() * qo.conjugate();
        if (e.w() < 0.0) e.coeffs() *= -1.0;  // 短い方へ回る
        const double s = std::sqrt(std::max(0.0, 1.0 - e.w() * e.w()));
        scenemath::Vec3 w(ctx.hwx, ctx.hwy, ctx.hwz);
        if (s > 1e-9) {
            const double angle = 2.0 * std::atan2(s, e.w());
            w += scenemath::Vec3(e.x(), e.y(), e.z()) / s * (angle * kRotGain * gain);
        }
        const double wl = w.norm();
        if (wl > kMaxAngular) w *= kMaxAngular / wl;
        if (std::isfinite(wl)) {
            physics_.setBodyVelocity(o.physId, cv, chrono::ChVector3d(w.x(), w.y(), w.z()));
        }
    }

    const scenemath::Vec3 pos(tr.px, tr.py, tr.pz);
    const scenemath::Vec3 target(ctx.px, ctx.py, ctx.pz);
    const scenemath::Vec3 vel(cv.x(), cv.y(), cv.z());
    const scenemath::Vec3 handVel(ctx.hvx, ctx.hvy, ctx.hvz);
    // 刻みが粗い（30 Hz など）と陽に掛けた硬いサーボは行き過ぎて振れるので、1 ステップで
    // 速度の差を 9 割まで・位置のずれを 6 割までしか詰めない利得で頭打ちにする。
    const double kp = std::min(kStiffness * gain, 0.6 / (dt * dt));
    const double kd = std::min(kDamping * std::sqrt(gain), 0.9 / dt);
    scenemath::Vec3 accel = kp * (target - pos) + kd * (handVel - vel);
    const double a = accel.norm();
    const double maxA = kMaxAccel * gain;
    if (a > maxA) accel *= maxA / a;
    // 重力ぶん（物ごとに重力を切ってあれば足さない）。
    if (o.desc.gravity) {
        const ed::SimSettings sim = editor_.sim();
        accel -= scenemath::Vec3(sim.gravityX, sim.gravity, sim.gravityZ);
    }
    if (!std::isfinite(accel.x()) || !std::isfinite(accel.y()) || !std::isfinite(accel.z())) {
        return;
    }
    const scenemath::Vec3 force = accel * mass;
    physics_.applyForce(o.physId, chrono::ChVector3d(force.x(), force.y(), force.z()), dt);
}

void Scene::freezeDynamicBodies(bool frozen) {
    for (std::size_t i = 0; i < boxes_.size(); ++i) {
        const GameObject& o = boxes_[i];
        if (!o.alive || o.physId == GameObject::kInvalidId) continue;
        if (o.desc.fixed || o.desc.kinematic || !o.desc.nodebeam.empty()) continue;
        physics_.setBodyFixed(o.physId, frozen);
        graphRt_.fixedTouched.insert(i);
    }
}
