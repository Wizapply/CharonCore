// エンジンの係の登録（EngineComponents.h の冒頭が全体）。
#include "app/EngineComponents.h"

#include <memory>

#include "components/ClothComponent.h"
#include "components/ControlComponent.h"
#include "components/EditorComponent.h"
#include "components/EffectsComponent.h"
#include "components/FluidComponent.h"
#include "components/PhysicsControlComponent.h"
#include "components/PrefabComponent.h"
#include "components/SoftTireComponent.h"
#include "components/DebugMarksComponent.h"
#include "components/ScatterComponent.h"
#include "components/SharedMemoryComponent.h"
#include "components/NodeBeamComponent.h"
#include "components/TerrainComponent.h"
#include "components/VehicleComponent.h"
#include "physics/PhysicsTuning.h"
#include "scene/Scene.h"

EngineComponents addEngineComponents(Scene& scene, PhysicsTuning& tuning,
                                     const wizengine::shm::ShmOptions* shm) {
    EngineComponents out;
    // ブラウザの物理の調整（レート・サブステップ・Pause・Reset など）。値は tuning へ書き、
    // 物理のループ（PhysicsLoop）が読む。
    scene.addComponent(std::make_unique<PhysicsControlComponent>(tuning));
    // テレインの筆（edit.terrain.brush）とカーソルの輪。EditorComponent より
    // 前に登録する: あちらは edit.* を全部受け止める（知らない種類も消費する）ため。
    scene.addComponent(std::make_unique<TerrainComponent>());
    // エディタモードの操作（配置・ジョイント・シーンの保存/読込）。物理の
    // レート系だけは PhysicsTuning を共有するので、それを渡しておく。
    scene.addComponent(std::make_unique<EditorComponent>(tuning));
    // 車両（<vehicle> を持つオブジェクト）。ブラウザの WASD を受け、
    // シミュレート中にサスとタイヤの力を車体へ掛ける。/stats へ計測値を
    // 出すために生ポインタも持っておく（所有は Scene）。
    auto vehicleOwner = std::make_unique<VehicleComponent>();
    out.vehicle = vehicleOwner.get();
    // 制御器（計算式をブロック線図として回す）。車両より先に登録する: 物理
    // ステップごとに運転入力の上書きを書き、車両がそのステップで使うため。
    // /scene と /control へ出すために生ポインタも持つ（所有は Scene）。
    auto controlOwner = std::make_unique<ControlComponent>(out.vehicle);
    out.control = controlOwner.get();
    scene.addComponent(std::move(controlOwner));
    // 共有メモリ（Windows / Linux）。外のプログラムとのチャンネルは制御器の shm:<名前> が
    // 読み書きし、この係は物の状態を毎パス公開する。作れなければ無いまま続ける。
    if (shm) {
        auto shmOwner = std::make_unique<SharedMemoryComponent>(*shm);
        out.shm = shmOwner.get();
        out.control->setSharedMemory(shmOwner->table());
        scene.addComponent(std::move(shmOwner));
    }
    // パーティクルのエミッタ（見た目だけ）。制御器の emitter:<名前>.rate が
    // そのステップの量を書くので、制御器より後に登録する。
    auto effectsOwner = std::make_unique<EffectsComponent>();
    out.control->setEffects(effectsOwner.get());
    scene.addComponent(std::move(effectsOwner));
    // 流体: 水面の浮力・抗力（物理）と、水面・流体粒子の描画。
    scene.addComponent(std::make_unique<FluidComponent>());
    // 布（<cloth> = カーテン・旗。見た目だけ）。Chrono の FEA のシェルを、布ごとの別の系で
    // ワーカースレッドに解かせる。/stats へ計測値を出すため生ポインタも持つ。
    auto clothOwner = std::make_unique<ClothComponent>();
    out.cloth = clothOwner.get();
    scene.addComponent(std::move(clothOwner));
    // 車輪の剛体のソフトタイヤ（<softtire>。見た目だけ）。路面の力は制御器の変数から読む。
    auto softTireOwner = std::make_unique<SoftTireComponent>(out.control);
    out.softTire = softTireOwner.get();
    scene.addComponent(std::move(softTireOwner));
    // ノード＆ビーム構造（<nodebeam> を付けたオブジェクト = 汎用のソフトボディの網）。
    // "drive" は消費しないので VehicleComponent より前でも後でもよいが、空気の上書き
    // （制御器）を読むので制御器より後に置く。/stats へ計測値を出すため生ポインタも持つ。
    auto nodeBeamOwner = std::make_unique<NodeBeamComponent>();
    out.nodeBeam = nodeBeamOwner.get();
    scene.addComponent(std::move(nodeBeamOwner));
    scene.addComponent(std::move(vehicleOwner));
    // プレハブ（見た目の部品）の描画。車両の車輪姿勢は VehicleComponent から。
    scene.addComponent(std::make_unique<PrefabComponent>(out.vehicle));
    // 物理の目印（重心・接触点・当たり判定の枠）。World タブの「表示」で出す。
    scene.addComponent(std::make_unique<DebugMarksComponent>());
    // テレインの散布物（木や小物）の描画。
    scene.addComponent(std::make_unique<ScatterComponent>());
    return out;
}
