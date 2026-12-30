#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <math/vec3.h>
#include <nlohmann/json.hpp>

#include "document/EditorTypes.h"
#include "nodebeam/FlexBody.h"
#include "nodebeam/NodeBeamSolver.h"
#include "nodebeam/NodeBeamTypes.h"
#include "scene/SceneComponent.h"

// ノード＆ビーム構造（BodyDesc::nodebeam のオブジェクト = 汎用のソフトボディの網。資産は
// EditorState::nodeBeamAssets、書式は nodebeam/NodeBeamXml.h）。網の形は資産が決めるので、
// この係は何の形か（車か橋か）を知らない。
//
//   onCommand     (INPUT)   … "drive" {throttle, brake, steer, handbrake} を atomic に
//                             置く。**消費しない**（false を返す）= VehicleComponent の
//                             剛体の車両も同じ入力で走る。資産に車輪・<powertrain>・舵の
//                             ビームがあれば使う（無ければ入力は効かない）。
//   onPhysicsStep (PHYSICS) … シミュレート中、物ごとの nodebeam::Solver を回す（物理
//                             1 ステップを 2000 Hz 以上のサブステップに割る）。ノードが
//                             当たるのは地面の面・テレイン・シーンの剛体（箱・球・
//                             プレハブの collide 部品）で、動く剛体には接触の力積を
//                             逆向きに返す（applyForceAtPoint + 力の対 = 押せばずれる、
//                             ぶつければ飛ぶ）。最後に Chrono 側の代理のボディ（geom の
//                             無い固定のフレーム）を構造のノードに当てはめた姿勢へ置き
//                             直す = カメラの追従（イベントの cameraLookAt など）・
//                             制御器の body:<名前>.x・選択がそのまま効く。
//                             シミュレートの開始・Reset（runGeneration）・資産の網の変更で
//                             設計の姿勢から作り直す（へこみも直る）。
//   onEditorStep  (PHYSICS) … 実行状態を捨てる（エディタは設計の姿勢を描く）。
//   onRender      (RENDER)  … flexbody（glTF の頂点を網に結び付けた見た目、nodebeam/FlexBody）を
//                             プリミティブごとの変形メッシュ（Renderer::addSoftShape、滑らかな
//                             法線）で描く。シミュレート中は物理パスの間を補間したノードの位置、
//                             エディタは設計の網を代理の姿勢へ置いたもの。構造編集モード
//                             （EditorState::nodeBeamEditObject）の物はビームの線とノードの印を
//                             エディタカメラのビューに重ね、見た目は既定で隠す（網が見える）。
//
// ロック: visMutex_ は葉のロック（VehicleComponent と同じ約束）。
class NodeBeamComponent : public SceneComponent {
public:
    bool onCommand(Scene& scene, std::size_t camIndex, const nlohmann::json& msg) override;
    void onPhysicsStep(Scene& scene, double dt) override;
    void onEditorStep(Scene& scene, double dt) override;
    void onObjectsCleared(Scene& scene) override;
    void onPhysicsPassEnd(Scene& scene) override;
    void onRender(Scene& scene) override;

    // /stats 用（最初の物ぶん）。どのスレッドから読んでもよい。
    struct Snapshot {
        bool present = false;
        int count = 0;
        double rpm = 0.0;
        int gear = 0;
        double speed = 0.0;
        double clutch = 0.0;
        double damage = 0.0;
        int broken = 0;
        int deformed = 0;
        int wheels = 0;       // 付いている車輪
        int wheelCount = 0;   // 車輪の数
        bool powertrain = false;
        int nodes = 0;
        int beams = 0;
        int rate = 0;
        double ms = 0.0;  // 物理 1 ステップあたりの計算時間（全部の物の合計）
    };
    Snapshot snapshot() const;

private:
    using Desc = wizengine::nodebeam::NodeBeamDesc;
    struct Run {
        std::unique_ptr<wizengine::nodebeam::Solver> solver;
        std::shared_ptr<const Desc> desc;  // 作ったときの資産（網が変わったら作り直す）
        std::uint64_t generation = 0;
        std::uint64_t serial = 0;  // 作り直すたびに進む（描画の補間の切れ目）
        double reach = 1.0;        // 静止位置の外接球の半径
        wizengine::nodebeam::Vec3 center;  // 外接箱の中心（資産のローカル）
    };
    // 描画へ渡す 1 体ぶんの写し（ノードのワールド位置と、ビームの状態）。
    struct VisFrame {
        std::uint64_t generation = 0;  // 作ったときの Scene::runGeneration
        std::uint64_t serial = 0;      // 作ったときの Run::serial
        std::vector<float> nodes;          // 3 個で 1 ノード
        std::vector<std::uint8_t> beams;   // 0 = 無傷、1 = へこんだ、2 = 切れた
    };
    // RENDER スレッドの描画スロット。
    struct Draw {
        std::shared_ptr<const Desc> desc;            // 結び付けた資産
        std::vector<wizengine::nodebeam::FlexPart> parts;
        std::vector<std::size_t> slots;              // parts と同じ並び
        bool bound = false;                          // parts が desc に結び付け済み
        float color[3] = {-1.0f, -1.0f, -1.0f};      // tint の部品に最後に入れた色
        wizengine::editor::MaterialDesc material;
        bool hidden = false;                         // 頂点を 1 点に潰して隠している
    };

    // 名前の資産（RENDER / PHYSICS が自分の写しから引く）。
    static std::shared_ptr<const Desc> findAsset(
        const std::vector<std::shared_ptr<const Desc>>& list, const std::string& name);
    void releaseDraw(Scene& scene, Draw& d);
    void bindDraw(Scene& scene, Draw& d, const std::shared_ptr<const Desc>& desc);
    std::shared_ptr<const wizengine::nodebeam::FlexMeshData> flexMesh(const std::string& file);

    // ---- INPUT → PHYSICS ----
    std::atomic<double> throttle_{0.0};
    std::atomic<double> brake_{0.0};
    std::atomic<double> steer_{0.0};
    std::atomic<double> handbrake_{0.0};

    // ---- PHYSICS 専用 ----
    std::map<std::size_t, Run> runs_;
    std::uint64_t buildSerial_ = 0;
    std::vector<std::shared_ptr<const Desc>> physAssets_;
    std::uint64_t physAssetVersion_ = ~std::uint64_t(0);
    std::vector<wizengine::editor::PrefabDesc> prefabs_;
    std::uint64_t prefabVersion_ = ~std::uint64_t(0);
    // onPhysicsStep の下書き（入れ物だけ使い回す。中身は毎回作り直す）: 物ごとの当たり
    // 形状と tag → オブジェクト番号、描画へ渡す写し（毎ステップ visuals_ と swap）と、
    // そのステップで書いた番号（昇順）。
    std::vector<wizengine::nodebeam::Collider> colliders_;
    std::vector<std::size_t> tagObject_;
    std::map<std::size_t, VisFrame> visBuild_;
    std::vector<std::size_t> visKeys_;

    // ---- PHYSICS → RENDER（visMutex_ の下）----
    std::mutex visMutex_;
    std::map<std::size_t, VisFrame> visuals_;  // 物理スレッドが最後に書いたもの
    std::map<std::size_t, VisFrame> visPrev_, visCur_;  // 物理パスの区切りの前回 / 今回

    // ---- RENDER 専用 ----
    std::map<std::size_t, Draw> draws_;
    std::vector<std::shared_ptr<const Desc>> renderAssets_;
    std::uint64_t renderAssetVersion_ = ~std::uint64_t(0);
    std::uint64_t objectsEpoch_ = 0;  // Scene::objectsEpoch（変わったら draws_ を全部捨てる）
    std::map<std::string, std::shared_ptr<const wizengine::nodebeam::FlexMeshData>> meshes_;
    std::map<std::string, bool> meshWarned_;
    std::vector<float> pos_, nrm_, nodes_;
    std::vector<filament::math::float3> lines_;
    // 構造編集モードの線（細線セット。消す口が無いので 1 組を使い回す）:
    // 0 = ビーム、1 = 選んだノードのビーム、2 = ノードの印、3 = 選んだノードの印。
    std::size_t lineSets_[4] = {std::size_t(-1), std::size_t(-1), std::size_t(-1),
                                std::size_t(-1)};
    bool linesShown_ = false;

    // ---- 計測値（PHYSICS → HTTP）----
    std::atomic<int> count_{0};
    std::atomic<double> rpm_{0.0}, speed_{0.0}, clutch_{0.0}, damage_{0.0}, ms_{0.0};
    std::atomic<int> gear_{0}, broken_{0}, deformed_{0}, wheels_{0}, wheelCount_{0}, nodesN_{0},
        beamsN_{0}, rate_{0};
    std::atomic<bool> powertrain_{false};
};
