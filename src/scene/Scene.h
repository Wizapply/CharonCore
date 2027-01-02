#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <math/vec3.h>

#include "scene/SceneSystemConfig.h"
#include "scene/BoxController.h"
#include "scene/CameraObject.h"
#include "xr/XrHand.h"           // updateXrHands の手
#include "scene/EditorState.h"
#include "document/EditorTypes.h"
#include "core/GltfClips.h"  // motionFiles_ の GltfClip
#include "core/PadState.h"
#include "scene/GameObject.h"
#include "scene/SceneComponent.h"
#include "scene/SceneMath.h"  // cameraRay の Basis / Vec3
#include "scene/LibraryFlow.h"  // LibraryBaseline / LibraryKind
#include "scene/UiJson.h"      // uijson::Cache
#include "scene/UiHit.h"       // XR の手のレイの押下（ButtonHit）
#include "scene/UiState.h"
#include "ui/UiMeshFormat.h"  // plateMeshToOverlay の UiMeshData
#include "ui/UiPlane.h"     // canvasPlane の CanvasPlane
#include "document/SceneDocument.h"
#include "audio/AudioFrame.h"   // buildAudioFrame
#include "fluid/Atmosphere.h"     // 空気の状態（AirState / AirOverride）
#include "physics/MeshCollision.h"  // CollisionTriangles
#include "physics/PhysicsWorld.h"  // for BodyTransform
#include "physics/SolidStress.h"
#include "terrain/TerrainFile.h"     // TerrainLayers（層の定義を値で持つ）
#include "terrain/TerrainUndo.h"     // TerrainEdit / GridRect（ストロークの状態が値で持つ）

class GizmoComponent;
namespace wizengine {
class Renderer;
namespace drop {
struct Shape;
}
namespace terrain {
class HeightField;
class TerrainLibrary;
struct TerrainResolution;
struct TerrainFrame;
struct BrushStamp;
}
}

// One scene tying physics bodies to their renderables, split for threading:
//   - build()          : set up both engines (single-threaded, before threads)
//   - stepPhysics(dt)  : PHYSICS thread - advance the sim, snapshot poses
//   - stepEditor(dt)   : PHYSICS thread - editor mode: no integration, just
//                        apply edits and keep the snapshot fresh
//   - reset()          : PHYSICS thread - put everything back where it was placed
//   - applyToRenderer(): RENDER thread  - push the latest poses to renderables
// The pose snapshot is the only shared state between the two threads.
// Engine defaults live in SceneConfig.h; scene content (objects, joints,
// events) lives in the scene document (assets/scenes/*.xml). The
// implementation is split by concern: Scene.cpp (build / step / render sync),
// SceneEdit.cpp (editor ops), SceneEvents.cpp (grab + event graphs),
// SceneSerialize.cpp (document + browser JSON), SceneTerrain.cpp (terrain
// grid / collision), SceneTerrainRender.cpp (terrain render sync),
// SceneTerrainSculpt.cpp (brush strokes), SceneTerrainFile.cpp (terrain <->
// document, .terrain files and browser JSON), SceneTerrainEdit.cpp
// (edit.terrain ops) and SceneTerrainPaint.cpp (auto paint); SceneInternal.h
// is shared.
//
// ---- 2つのモード ----------------------------------------------------------
// エディタモードは物理を進めない。オブジェクトを置き、大きさや質量を決め、
// ジョイントを設計する時間。シミュレートモードは今までどおり Chrono を回す。
// 切り替えは EditorState 経由で要求し、実際の遷移は物理スレッドが行う
// （PhysicsWorld を触れるのがそのスレッドだけだから）。
//
// オブジェクトの追加・削除も同じ経路を通る:
//   INPUT スレッド  … EditorState に操作を積む
//   PHYSICS スレッド … Chrono のボディを作り、boxes_ に足す
//   RENDER スレッド  … まだレンダラブルが無いオブジェクトの分を作る
// boxes_ の「構造」を触るときだけ objectsMutex_ を取る。物理スレッドは唯一の
// 書き手なので読むときは取らなくてよいが、他のスレッドは必ず lockObjects()。

class Scene {
public:
    // sys は実行環境の設定（config.json の "scene" / "physics"。
    // scene/SceneSystemConfig.h）。カメラのスロット数（1〜kMaxCameraSlots
    // = core/SceneLimits.h に丸める）・エディタカメラ・起動時のシーンと
    // モード・休止・バックエンドの選び方。
    Scene(PhysicsWorld& physics, wizengine::Renderer& renderer,
          SceneSystemConfig sys = {});
    // .cpp で定義する（テレインの窓口と Undo を前方宣言の型の unique_ptr で
    // 持つため。完全な型が見える所で壊す）。
    ~Scene();

    // The scene's cameras. Each one has its own Filament view and its own
    // browser endpoint; index 0 is the default camera. Input events are routed
    // to one of these (input thread); the render loop draws each in turn.
    // スロットは SceneSystemConfig::maxCameras 個の固定プールで、エディタの追加・削除は
    // cameraActive の上げ下げ（エンドポイントは起動時に全部できている）。
    CameraObject& camera(std::size_t index = 0) { return *cameras_[index]; }
    std::size_t cameraCount() const { return cameras_.size(); }
    // 「削除」されたスロットは false。書くのは物理スレッド（camera.add/remove
    // の Op）。他のスレッドから読むときは lockObjects() を先に取る。
    bool cameraActive(std::size_t index) const {
        return index < camerasActive_.size() && camerasActive_[index] != 0;
    }
    // カメラ index のビューの番号（無効なカメラ・まだビューが決まっていなければ -1）。
    // RENDER スレッドのオブジェクトのロックの中（onRender）から読む。
    int cameraViewIndex(std::size_t index) const;

    // One grab/push component per camera, so each viewer holds and drives its
    // own object without fighting over a shared selection.
    BoxController& boxController(std::size_t cameraIndex = 0) {
        return *controllers_[cameraIndex];
    }

    // ---- マウスで掴んでいる状態（PHYSICS スレッド）--------------------------
    // 「どの物を、カーソルのどの点へ」。掴んだ時点の奥行きを覚えておき、その
    // 平面上でカーソルの指す点を返すので、カメラを回しても物が寄って来ない。
    // 使い道は 2 つ: エディタモードの置き直し（BoxControlComponent）と、
    // シミュレート中の引き寄せ（イベントグラフの onGrab / grabPull）。
    // **掴んだら勝手に動く、という配線はエンジンには無い**: 動かすかどうかは
    // イベントアセット次第（既定シーンに付いている "pickup" がそれ）。
    struct PointerGrab {
        bool valid = false;
        std::size_t camera = 0;
        std::size_t index = 0;   // オブジェクト番号
        std::size_t physId = 0;
        double objX = 0.0, objY = 0.0, objZ = 0.0;  // 物のいまの位置
        double tgtX = 0.0, tgtY = 0.0, tgtZ = 0.0;  // カーソルが指す点
        // 指で掴んでいる（ブラウザのタッチ・スマホの画面モード）。OnGrab の source で
        // マウスと分ける（既定の pickup = マウスと手、pickup_touch = タッチ）。
        bool touch = false;
        // XR の手で掴んでいる（Scene::updateXrHands）: 手が求める向きと、手の速度・
        // 角速度（ワールド）。grabPull はこれで位置に加えて向きも手に合わせる。
        bool hand = false;
        double qw = 1.0, qx = 0.0, qy = 0.0, qz = 0.0;
        double hvx = 0.0, hvy = 0.0, hvz = 0.0;
        double hwx = 0.0, hwy = 0.0, hwz = 0.0;
    };
    bool pointerGrab(std::size_t cameraIndex, PointerGrab& out);

    // ---- XR の手（OpenXR の HMD のコントローラ。SceneXrHands.cpp）----------------
    // RENDER スレッド: 左右の手（ワールド）を渡す。applyToRenderer の後・目を描く前に
    // 毎フレーム（main の xr モード）。ここで
    //   * 握りボタンを押した瞬間に、手の近く（無ければ指す向きのレイの先 10 m まで）の
    //     動く物を掴む（離すまで、掴んだときの手との位置関係を保つ目標を出す）。
    //     動かすのは PHYSICS のイベントアセット（OnGrab → grabPull = 既定の pickup）で、
    //     マウスの掴みと同じ配線 = スクリプトを外せば手で掴んでも動かない。
    //   * トリガーを引いている間は放物線で着地点を狙い、離したらそこへ跳ぶ（テレポート。
    //     地面とテレインの上だけ・急な斜面は不可。頭の真下が着地点に来るように足元を置く）。
    //   * 手の印・レイ・放物線を描く（シーンのレイヤ = HMD の目にも映る）。
    // camera = HMD で見ている XR カメラ、headWorld = 頭（目の中点）のワールドの位置。
    void updateXrHands(std::size_t camera, const wizengine::xr::HandInput hands[2],
                       const wizengine::xr::Vec3& headWorld);
    // INPUT: カーソル / 指の押下の標本を OnTouch へ積む（SceneTouch.cpp）。BoxController を書き換えた
    // 後に呼ぶ（物理の側は「積んだ標本 → BoxController の今の値」の順に読む）。
    void pushPointerTouch(std::size_t camera, bool down, double ndcX, double ndcY, bool touch);
    // 引っぱり線（カメラごと）。物理スレッドが書き、描画スレッドが読む。
    // シーンの中の線として描くので、どのカメラから見ても同じフレームに乗る。
    void setGrabLine(std::size_t cameraIndex, bool on, double ax, double ay,
                     double az, double bx, double by, double bz);
    void clearGrabLines();
    bool grabLine(std::size_t cameraIndex, double* from3, double* to3) const;

    // ---- ライト ------------------------------------------------------------
    // GameObject と同じ「設計値 + 実体番号」の対。書くのは物理スレッド
    // （light.* の Op とギズモのドラッグ）、実体（Filament のライト）の生成・
    // 破棄・反映は RENDER スレッド（syncLights）。構造を他スレッドから読む
    // ときは lockObjects()。ライトに物理は無いので Chrono には触らない。
    struct LightItem {
        wizengine::editor::LightDesc desc;
        std::size_t renderId = GameObject::kInvalidId;
        bool alive = true;
        bool stateDirty = true;  // 色・強さ・位置・向きの変更（実体は保つ）
        bool rebuild = false;    // 種類・影・減衰・円錐角: 実体を作り直す
        // イベントグラフのアクションが与える実行時の上書き。desc（設計値）は
        // 書き換えず、シミュレート停止で元へ戻る（オブジェクトの色と同じ）。
        bool hasRuntimeColor = false;
        wizengine::editor::Color3 runtimeColor;
        bool hasRuntimeIntensity = false;
        double runtimeIntensity = 0.0;
    };
    std::size_t lightCount() const { return lights_.size(); }
    LightItem& lightItem(std::size_t i) { return lights_[i]; }
    bool lightAlive(std::size_t i) const {
        return i < lights_.size() && lights_[i].alive;
    }

    // ---- glTF メッシュアセット（シーン文書の <asset><mesh/>）--------------
    // 文書の宣言（desc）と、実体側の遅延キャッシュ。modelId は RENDER
    // スレッドが最初に描くときに読み込む（Filament を触れるのはそのスレッド
    // だけ）。hull は PHYSICS スレッドが最初に当たり判定へ使うときに読み込む
    // （cgltf の CPU 処理だけ）。構造を他スレッドから読むときは lockObjects()。
    struct MeshAsset {
        wizengine::editor::MeshAssetDesc desc;
        std::size_t modelId = GameObject::kInvalidId;  // Renderer のモデル番号
        bool loadFailed = false;  // 読めなかった（毎フレーム試さない）
        std::vector<chrono::ChVector3d> hull;  // 凸包の点群（空 = 無し）
        bool hullTried = false;
        // 三角メッシュそのまま（<geom collision="trimesh">）。凸包と同じく
        // 最初に使うときに読む。
        wizengine::CollisionTriangles trimesh;
        bool trimeshTried = false;
        // プリミティブごとの凸包の点（<geom parts="true">）。同じく最初に使うときに読む。
        std::vector<std::vector<chrono::ChVector3d>> parts;
        bool partsTried = false;
        // 当たり判定の点（凸包 / 三角形）の外接箱の半寸法（空気抵抗の面積用）。
        wizengine::editor::Vec3d boundsHalf{0.0, 0.0, 0.0};
        bool boundsDone = false;
    };

    // ジョイントの計測値（直前のステップの反力と破断）。物理スレッドが
    // stepPhysics で書き、HTTP スレッド（/scene）と RENDER スレッド（線の
    // 表示）が読む。poseMutex_ の下。
    struct JointStat {
        double force = 0.0;   // 拘束の反力 (N)。ばねはばね力
        double torque = 0.0;  // 反トルク (N·m)。モータの出力もここ
        bool broken = false;  // breakForce を超えて外れた
        bool enabled = true;  // 外していない（制御器の joint:<名前>.enabled・文書の enabled）
        bool measured = false;  // 未計測と無荷重を区別
    };
    std::vector<JointStat> jointStats();

    // 直前のステップが作った接触 1 点ぶん（物理スレッドが stepPhysics で書き、
    // HTTP スレッド（/scene）が読む。poseMutex_ の下）。番号はオブジェクト番号
    // （地面とテレインは -1）で、イベントの衝突トリガーと同じ寄せ方をする。
    // 用途は検証と外からの計測で、エンジン内部はこの値を使わない。
    struct ContactStat {
        int a = -1, b = -1;        // オブジェクト番号（a < b。地面・テレインは -1）
        double force = 0.0;        // 接触力の大きさ (N)
        double normalForce = 0.0;  // その法線成分 (N)
        double nx = 0.0, ny = 0.0, nz = 0.0;  // 法線（a から b へ向く）
        double depth = 0.0;        // めり込み (m、正 = 重なり)
    };
    // 1 ステップぶんに出す接触点の上限（粒や土で何万点も出るため）。
    static constexpr std::size_t kMaxContactStats = 1024;
    std::vector<ContactStat> contactStats();
    // 文書のジョイント番号 → 物理のジョイント番号（シミュレートしていない・
    // 作れなかったものは PhysicsWorld::kInvalidJoint）。PHYSICS スレッド専用
    // （制御器のアクチュエータが setJointMotorTarget に使う）。
    // 制御器の shaft:<名>（約束 v52）。shaftIndexOf は張った軸の並び（無ければ -1）、shaftPartOf は
    // 名前の部品の並び（part 0 = 歯車・1 = クラッチ・2 = 燃焼エンジン、無ければ -1）。shaftReading は直前の
    // 物理のパスの終わりの軸の角速度 / 回転角（無ければ 0）。setShaftPart は物理スレッドから呼ぶ。
    int shaftIndexOf(const std::string& name) const;
    int shaftPartOf(int part, const std::string& name) const;
    double shaftReading(int shaft, bool angle) const;
    void setShaftPart(int part, int index, double value);
    std::size_t jointPhysId(std::size_t index) const {
        return index < jointPhysIds_.size() ? jointPhysIds_[index]
                                            : PhysicsWorld::kInvalidJoint;
    }
    // オブジェクト番号 → 物理のボディ番号（-1 = 地面。消えた物は kInvalidId）。PHYSICS スレッド専用
    // （制御器の contact:<a>/<b>.enabled が setPairContactEnabled に使う）。
    std::size_t bodyPhysId(int objectIndex) const { return jointBodyId(objectIndex); }
    // シミュレートの「やり直し」の回数（開始・停止・Reset で進む）。
    // 実行状態を持つ係（制御器）が、これが変わったら状態を捨てる。
    std::uint64_t runGeneration() {
        std::lock_guard<std::mutex> lk(poseMutex_);
        return rigGeneration_;
    }

    // ---- バックエンドの自動切替（B）------------------------------------------
    // 既定は SceneSystemConfig::backend（config.json、Core）。Multicore が扱えない機能
    // （FEA のケーブル・ChLoad のブッシュ / 定常荷重・直接法と MINRES・
    // HHT / Newmark・モーダル解析）を文書が使っていたら Core、無くて
    // ソフトボディがあるかボディが多ければ Multicore（multicoreForSoftBodies /
    // multicoreMinBodies）、どちらでもなければ既定。接触の解き方（nsc /
    // smc）も系の種類なので同じ口。
    // 判定と切替はシミュレート開始・設定変更・読込のたび（syncBackend）。
    // いま何で動いていて、なぜかは backendNote（/scene と /stats に出す）。
    std::string backendNote();
    // 直近のモーダル解析の結果（Hz、昇順。無ければ空）。poseMutex_ の下。
    std::vector<double> modalFrequencies();

    // ---- 地面（文書の <ground>）--------------------------------------------
    // 地面があるか（削除 = <ground enabled="false"> でないか）。PHYSICS
    // スレッドか objectsMutex_ を持って呼ぶ（ground_ と同じ約束）。
    bool groundEnabled() const { return ground_.enabled; }
    // テレインが文書上あるか（Missing も含む）。約束は groundEnabled と同じ。
    bool hasTerrain() const { return hasTerrain_; }
    // 置き場所（Transform）。読むのは groundEnabled と同じ約束。
    const wizengine::editor::Vec3d& groundPosition() const { return ground_.position; }
    const wizengine::editor::Vec3d& groundRotation() const { return ground_.rotation; }
    // 物理の床の半寸法（m、床の面の中心から X / Z へ）。読むのは groundEnabled と同じ約束。
    double groundHalf() const { return ground_.half; }
    const wizengine::editor::Vec3d& terrainPosition() const { return terrain_.position; }
    const wizengine::editor::Vec3d& terrainRotation() const { return terrain_.rotation; }
    // ギズモの移動 / 回転（PHYSICS thread、onEditorStep から毎フレーム来うる）。
    // 地面は物理の床を置き直し（作り直さない）、テレインはフレームを差し替える
    // だけ（格子・メッシュ・当たり判定は作り直さない）。角度はオイラー角（度）。
    void moveGround(double x, double y, double z);
    void rotateGround(double xDeg, double yDeg, double zDeg);
    // テレインのギズモは「中心の地表」に出す（原点 = 中心の最低点は丘の下に
    // 埋もれて見えないため）。moveTerrain はこの点の新しい位置を受け、
    // rotateTerrain はこの点を中心に回す（どちらも terrain_.position へ換算）。
    void moveTerrain(double x, double y, double z);
    void rotateTerrain(double xDeg, double yDeg, double zDeg);
    wizengine::editor::Vec3d terrainHandlePoint() const;
    // 水面と流体粒子のギズモ（PHYSICS thread、毎フレーム来うる。設計値を書くだけ =
    // 流体粒子の実体はシミュレート開始で作る）。水面は位置（y = 静水面）と広さ
    // （全幅 X / Z）、流体粒子は箱ごとの中心と大きさ（全幅）、moveFluid は全部の箱の
    // 中心（箱の中心の平均）を新しい位置へ平行移動する。値が変わらなければ書かない。
    void moveWater(double x, double y, double z);
    void resizeWater(double sizeX, double sizeZ);
    void moveFluidBlock(int block, double x, double y, double z);
    void resizeFluidBlock(int block, double sx, double sy, double sz);
    void moveFluid(double x, double y, double z);

    // ---- テレイン（文書の <terrain>）--------------------------------------
    // 高さ格子の実体（読み取り専用）。無ければ nullptr。格子は差し替えるたびに
    // 新しく作る（中身は書き換えない）ので、受け取った shared_ptr はそのまま
    // 別スレッドで読み続けてよい。どのスレッドから呼んでもよい（専用の
    // 末端ロック terrainFieldMutex_ だけを取る = 他のロックの中から呼べる）。
    std::shared_ptr<const wizengine::terrain::HeightField> terrainField() const;
    // 高さ格子と、テレインのフレーム（置き場所 + 回転。格子は原点基準 =
    // terrain/TerrainFrame.h）を組で返す。格子と姿勢は同じロックの中で取り、
    // フレームはロックを放してから組んで frame に返す（null なら組まない）。
    // 格子を問い合わせる側はこの組で使う（片方だけ新しい組を見ない）。格子を
    // 問い合わせる側（車輪のレイ・筆）のフレームはここで組む（物理の接触へは
    // setTerrainFrame で姿勢のまま渡す）。スレッドの扱いは terrainField() と同じ。
    std::shared_ptr<const wizengine::terrain::HeightField> terrainField(
        wizengine::terrain::TerrainFrame* frame) const;
    // テレインの散布物（.terrain の TREE。読み取り専用、null にはならない = テレインが
    // 無ければ既定）。格子と同じく差し替えるたびに新しく作るので、受け取った
    // shared_ptr はそのまま別スレッドで読み続けてよく、散布物の中身（原型・配置の
    // (u, v)）が変わったかはポインタの比較で分かる。置いた結果（ワールドの位置・
    // 高さ）は格子と置き場所にもよるので、それを使う側は格子（terrainField）の
    // ポインタとフレームも見ること。スレッドの扱いは terrainField() と同じ（末端
    // ロック terrainFieldMutex_）。
    std::shared_ptr<const wizengine::terrain::TerrainScatter> terrainScatter() const;
    // 高さ格子・テレインの姿勢（文書の pos + euler。描画の変換は
    // toFilament(pose) = テレイン本体と同じ）・散布物の 3 つを 1 回のロックで組で
    // 返す（散布物を地表に載せて描く側用）。objects のロックを持たない呼び手
    // （HTTP・物理）が terrainField と terrainScatter を別々に取ると、新しい散布物と
    // 古い格子の組を一瞬見ることがあるが、この口ならどの呼び手でも組がずれない
    // （RENDER の applyToRenderer の中は objects のロックを持つので、別々に取っても
    // ずれない）。散布物は terrainScatter() と同じく null にならない。スレッドの
    // 扱いは terrainField() と同じ（末端ロック terrainFieldMutex_）。
    std::shared_ptr<const wizengine::terrain::HeightField> terrainFieldAndScatter(
        BodyTransform& pose,
        std::shared_ptr<const wizengine::terrain::TerrainScatter>& scatter) const;
    // テレインの当たり判定のボディ（rebuildTerrainBody）は自前の接触の相手の
    // ゴースト 1 個（PhysicsWorld::setTerrain が返す番号。GameObject ではない =
    // boxes_ に入らず、選択・掴み・イベントの対象にならない）。以下 2 つは
    // PHYSICS スレッド専用。当たり判定は edit.terrain のたびにその場で張り
    // 直す（格子を渡し直すだけ）ので、高さ格子（terrainField）と常に一致している
    // （筆のストローク中だけは終わるまで遅れる = endTerrainStroke が張る）。
    // id がテレインのボディ（ゴースト）か。接触の相手を「地面」と見なしたい側
    // （イベントの衝突・車両の診断）用。
    bool isTerrainBody(std::size_t id) const {
        return terrainPhysId_ != PhysicsWorld::kInvalidId && id == terrainPhysId_;
    }
    // テレインの当たり判定があるか（作れなかった・自前の接触を張れない
    // （Multicore）・テレインが無いなら false）。
    bool hasTerrainCollision() const { return terrainPhysId_ != PhysicsWorld::kInvalidId; }

    // ---- テレインの筆のストローク（SceneTerrainSculpt.cpp、すべて PHYSICS thread）--
    // 1 ストローク = begin → stamp（1 パスに 1 回）× N → end。格子は 1 パスに
    // 1 回コピーして差し替え（editTerrainField）、描画は触ったチャンクだけ
    // 作り直す。当たり判定の張り直しはストローク中は止め、end で 1 回。Undo は
    // 1 ストローク = 1 段（end で積む）。
    // 始める。エディタモードでない・格子の無いテレイン（Missing）・テレイン無し
    // なら何もしない。ストローク中なら今のものを終えて（endTerrainStroke）から始める。
    void beginTerrainStroke();
    // 1 パスぶんのスタンプ（格子の座標 = ローカル）を当てる。ストロークの外
    // （= エディタでない）・空なら何もしない。各スタンプの maxHeight はここで
    // 今のテレインの高さの上限にその場で書き換える（呼び手は入れなくてよい。
    // 呼び手の配列を書き換えるのは、毎パスの確保を避けて容量を使い回すため）。
    // 塗り・消し（Paint / Erase）だけのパスは描画のスプラットだけを送り直し、
    // 当たり判定を触らない。
    void stampTerrain(std::vector<wizengine::terrain::BrushStamp>& stamps);
    // 終える。格子が変わっていれば Undo に 1 段積み、LOGI に回数と時間を出す。
    // ストローク中に飛ばした当たり判定の張り直しがあれば張り直す。
    // ストロークの外なら何もしない。
    void endTerrainStroke();
    // ストロークが開いているか（Scene が自分で閉じる - 他の編集・モード切替・
    // 形の変更 - ことがあるので、スタンプを渡す側が確かめる）。
    bool terrainStrokeActive() const { return terrainStroke_.active; }

    // Pick the object under a screen position, given in normalised device
    // coords (x, y in [-1, 1], y up), through the given camera. Selects it (or
    // clears that camera's selection on a miss) and returns the index or
    // BoxController::kNone. Called from the INPUT thread.
    std::size_t pickBoxAt(double ndcX, double ndcY, std::size_t cameraIndex);
    // カメラ cameraIndex から画面の点（NDC、x, y は -1〜1、y が上）を通るレイ。
    // basis = カメラの基底（レイの始点は basis.eye）、dir = 単位ベクトル。
    // 番号が範囲外・カメラが退化（視点 = 注視点、真上 / 真下向き）なら false
    // （そのとき basis / dir の中身は使わないこと）。選択・掴み・ギズモ・筆が同じレイを使うための 1 か所。
    // pickBoxAt と同じくどのスレッドからでも呼べる。
    bool cameraRay(std::size_t cameraIndex, double ndcX, double ndcY,
                   scenemath::Basis& basis, scenemath::Vec3& dir) const;
    // 板の Canvas（camera / world）の、カメラ cameraIndex から見た板（ui/UiPlane.h）。
    // world はどのカメラでも同じ板（euler → 向きは SceneMath。<canvas body> があれば
    // 付け先の姿勢を掛ける = canvasAnchor）、ビルボードの world と camera はそのカメラの今の
    // 視点から（viewBasis。HMD で見ているカメラは頭の姿勢）。overlay・番号が範囲外・
    // カメラが退化・板の大きさが 0・付け先の物が無いなら false。
    // 描画（その時点のカメラ = 描くフレームの視点）と当たり（cameraRay と同じカメラ）が
    // 同じ板を使うための 1 か所。カメラの値は atomic なので、どのスレッドからでも呼べる。
    bool canvasPlane(const wizengine::ui::CanvasDesc& desc, std::size_t cameraIndex,
                     wizengine::ui::CanvasPlane& out) const;
    // world の板の付け先（<canvas body="名前"> の物）の今の姿勢（描くフレームの姿勢 =
    // renderPoses_。RENDER が毎フレーム refreshCanvasAnchors で引いて置く）。名前の物が
    // 無い（消した・名前を変えた・打ち間違い）なら false = その板は出さない・当てない。
    // 末端のロック（canvasAnchorMutex_）だけを取るので、どのスレッドからでも呼べる。
    bool canvasAnchor(const std::string& body, scenemath::Vec3& pos,
                      scenemath::Quat& rot) const;
    // world の板の、ワールドでの中心と向き（pos / euler に付け先の姿勢を掛けた物。
    // ビルボードは入れない）。付け先の物が無ければ false。ギズモの原点と当たりが使う。
    bool worldCanvasFrame(const wizengine::ui::CanvasDesc& desc, scenemath::Vec3& center,
                          scenemath::Quat& rot) const;
    // world の板 canvas を、ワールドの位置 pos / 向き rot（nullptr = 変えない）へ置く
    // （ギズモ。付け先があればそのローカルへ直してから uiops::setCanvasPlacement で書く）。
    // PHYSICS（Canvas の設計値の書き手）。
    void placeCanvasWorld(int canvas, const scenemath::Vec3* pos, const scenemath::Quat* rot);
    // OpenXR モード: HMD で見ているカメラ camera の、頭の姿勢（トラッキング空間の座標。
    // pos = 両目の中点、rot = x y z w）。main が毎フレーム applyToRenderer の前に渡す。
    // camera の板とビルボードは、このカメラについてはリグの目ではなくこの頭から置く
    // （部屋の中で頭を動かしても付いてくる・首を傾けても画面に平行）。0.5 秒より古い値は
    // 使わない（HMD を外した等 = リグの目へ戻る）。
    void setHmdHead(std::size_t camera, const double pos[3], const double rot[4],
                    bool floorLevel);
    // ---- 見ている人の目と手（制御器の view: / hand: と、イベントの OnNear が読む）-----------
    // カメラ cameraIndex の目（ワールド）。HMD で見ているカメラで頭の姿勢が新しければ頭（hmd）。
    // rot = w x y z、前 = ローカルの -Z・上 = +Y。向きが決まらない（真上・真下を向いた）ときは
    // rotValid = false で位置だけ。番号が範囲外なら false。末端のロックだけ = どのスレッドからでも。
    struct ViewPose {
        double pos[3] = {0.0, 0.0, 0.0};
        double rot[4] = {1.0, 0.0, 0.0, 0.0};
        bool rotValid = false;
        bool hmd = false;
    };
    bool viewPose(std::size_t cameraIndex, ViewPose& out) const;
    // 「見ている人」のカメラ（HMD のカメラか、最後に操作した窓のカメラ。web とバッチは 0）。
    // 描画のループが毎フレーム伝える。音の耳と違って <audiolistener camera> では変わらない。
    void setViewerCamera(std::size_t camera) { viewerCamera_.store(camera); }
    std::size_t viewerCamera() const { return viewerCamera_.load(); }
    // 両手（0 = 左、1 = 右）の握り。見失った・0.5 秒より古い・前の走行の値は tracked = false
    // （ほかは既定値のまま）。どのスレッドからでも。
    struct HandPose {
        bool tracked = false;
        double pos[3] = {0.0, 0.0, 0.0};
        double rot[4] = {1.0, 0.0, 0.0, 0.0};  // w x y z
        double vel[3] = {0.0, 0.0, 0.0};
    };
    void handPoses(HandPose out[2]);
    // カメラ cameraIndex の画面の点（NDC）を通るレイが板の Canvas の面に当たる所の、
    // Canvas の設計の座標 (px, py) とレイの距離 distance（m。手前の板を選ぶのに使う）。
    // 板の外でも面に当たれば true（矩形の判定は呼び手）。面と平行・後ろ・板でなければ false。
    // 手前の物に隠れているかは見ない（計画の「今回やらないこと」）。
    bool canvasPointAt(const wizengine::ui::CanvasDesc& desc, std::size_t cameraIndex,
                       double ndcX, double ndcY, double& px, double& py,
                       double& distance) const;
    // カーソルの下（板の矩形の中）でカメラにいちばん近い板（そのカメラに出ている camera /
    // world の Canvas。唯一の決め方）。使い手は、シミュレート中のボタンの当たり（手前の板は
    // 後ろの板をふさぐ）と、エディタの選択枠の「枠の中の移動」（手前に別の板があれば当てない。
    // つまみはふさがない）。canvas = -1 なら無し。手前の物に隠れているかは見ない。
    struct UiPlatePoint {
        int canvas = -1;
        double x = 0.0, y = 0.0;  // 板の上の設計の座標
        double distance = 0.0;    // レイの距離（m）
    };
    UiPlatePoint plateUnderCursor(const wizengine::UiState::Snapshot& snap,
                                  std::size_t cameraIndex, double ndcX, double ndcY) const;
    // ワールドのレイ（始点 origin、単位ベクトル dir）が当たる板のうち、いちばん近い板
    // （カメラ cameraIndex に出ている camera / world の Canvas。maxDistance より遠い板は
    // 見ない）。XR の手のレイが使う（plateUnderCursor のレイ版。板はそのカメラから見た板 =
    // canvasPlane）。plane はその板（印を板の面に描くのに使う）。canvas = -1 なら無し。
    UiPlatePoint plateUnderRay(const wizengine::UiState::Snapshot& snap, std::size_t cameraIndex,
                               const scenemath::Vec3& origin, const scenemath::Vec3& dir,
                               double maxDistance, wizengine::ui::CanvasPlane* plane) const;
    // 板の Canvas の設計の画素で組んだメッシュ mesh（その場で書き換える）を、カメラ
    // cameraIndex の映像の上の overlay の座標（overlay = canvasRect の結果の Canvas。左上が
    // 原点・y 下。投影の縦横比はカーソルのレイ cameraRay と同じ）へ写す（板の上の選択枠を
    // 映像に重ねて描く）。
    // カメラの後ろに回った部分は切って捨てる（ui::clipMeshToHalfPlane）。何も残らない・板が
    // 作れなければ false。
    bool plateMeshToOverlay(const wizengine::ui::CanvasDesc& desc, std::size_t cameraIndex,
                            const wizengine::ui::Rect& overlay,
                            wizengine::ui::UiMeshData& mesh) const;
    // 板の Canvas の要素の矩形 rect（設計の画素）の辺りで、映像の 1 画素が設計の何画素か
    // （ui::designPerScreenPx の板版。選択枠のつまみの大きさ = 描く側と当たりが同じ値を
    // 使う）。測る点は矩形の中心、それがカメラの後ろなら見えている角。ビューの大きさは
    // viewWidth × viewHeight。どこも見えなければ false。
    bool plateDesignPerScreenPx(const wizengine::ui::CanvasDesc& desc, std::size_t cameraIndex,
                                int viewWidth, int viewHeight, const wizengine::ui::Rect& rect,
                                double& scale) const;
    // カメラ cameraIndex の視点と注視点（eye xyz, target xyz。選択枠を組み直すかの目印）。
    // 範囲外は全部 0。
    std::array<double, 6> cameraEyeTarget(std::size_t cameraIndex) const;
    // アセットパネルから足す world の Canvas の置き場所（唯一の決め方。uiops::apply の
    // placeWorld に渡す）: カメラ cameraIndex（送ってきたエディタカメラ）の注視点に、カメラの
    // 方を向けて立てる（傾けない = 回転は Y だけ。板の下が地面 y = 0 に埋まらないよう、中心は
    // 板の高さ sizeY の半分より下げない）。カメラが無ければ false。
    bool newWorldCanvasPlacement(std::size_t cameraIndex, double sizeY, wizengine::Vec3d& pos,
                                 wizengine::Vec3d& euler) const;

    // ---- Component & object access (for SceneComponent / ObjectAction) ----
    void addComponent(std::unique_ptr<SceneComponent> component);
    // INPUT thread: offers a browser command to every component; true when one
    // of them consumed it.
    bool dispatchCommand(std::size_t camIndex, const nlohmann::json& msg);
    // ギズモをドラッグしている間の動かした量（/input の応答に載せる。どのスレッドからでも）。
    // 掴んでいなければ空。
    std::string gizmoReadout(std::size_t camIndex) const;
    // ほかのスレッド（シミュレートの AI = AutoGenComponent の操作のワーカー）からコマンドを
    // 積む。INPUT スレッドが takePostedCommands で取り出して dispatchCommand へ渡す = ブラウザの
    // コマンドと同じ口・同じスレッド（コンポーネントの onCommand は INPUT スレッドだけが呼ぶ、
    // の約束を崩さない。検証もブラウザから来たときと同じ）。
    void postCommand(std::size_t camIndex, nlohmann::json msg);
    std::vector<std::pair<std::size_t, nlohmann::json>> takePostedCommands();
    // メッセージを送る（イベントのトリガー OnMessage が名前で受ける）。どのスレッドからでも。
    // シミュレート中だけ受け付ける（エディタでは false）。PHYSICS の runEventGraph が次の
    // ステップで取り出す。モードをまたいだ・Reset をまたいだメッセージは捨てる。
    bool postMessage(const std::string& name);
    // 押した回数と押下状態を同時に PHYSICS へ渡す。従来の Tap は回数だけを増やす。
    enum class KeyAction { Tap, Down, Up, Refresh };
    bool postKey(const std::string& name, std::size_t camera, KeyAction action);
    // ゲームパッド index（0 から）のいまの状態。送り手（ページ・窓）ごとに、変わったときと 300 ms
    // ごとに呼ぶ（途絶えたら 800 ms で手を離したことにする）。どのスレッドからでも。
    // index = pad::kPads + 手（0 = 左、1 = 右）は HMD のコントローラ（updateXrHands が毎フレーム渡す）。
    bool postPad(int index, std::size_t camera, wizengine::pad::State state);
    // このステップの入力（PHYSICS。stepPhysics の頭で 1 回取り出す。SceneInput.cpp）。
    struct KeyEdge {
        std::string name;
        bool down = false;
        std::size_t camera = 0;
        bool seen = false;  // ステップの前に runIdleInput が見た
    };
    struct PadEdge {
        int pad = 0;     // 0 から（pad::kPads より後ろは HMD の左右の手）
        int button = 0;  // pad::Button
        bool down = false;
        std::size_t camera = 0;
        bool seen = false;
    };
    struct PadSlot {
        wizengine::pad::State state;
        std::size_t camera = 0;  // 最後にボタンを変えた送り手のカメラ
    };
    struct StepInput {
        std::vector<KeyEdge> keys;  // 押した・離した順
        std::map<std::string, std::size_t> heldKeys;  // 押しているキー → カメラ
        std::vector<PadEdge> pads;
        std::array<PadSlot, wizengine::pad::kSlots> pad;  // 1 台ずつ、その後ろに HMD の左手・右手
        double wallDt = 0.0;  // 前に入力を見てからの実時間（押している間カメラを動かす量）
    };

    // 音を全部消しているか（イベントの appControl と、窓モードの config.json の audio.muted）。
    // エディタへ戻ると解ける。Reset とシーンの切り替えでは続く。
    void setAudioMuted(bool muted) { audioMuted_.store(muted); }
    // シミュレートを最初から（Reset）にする頼み。制御器のアクチュエータ scene:reset が立てる。
    // 物理のループ（app/PhysicsLoop）が次のパスの始めに reset コマンドと同じ道で Reset する
    // （ステップの途中で置き直さない）。
    void requestReset() { resetRequested_.store(true); }
    // 動く物（設計で固定でもキネマティックでもない物）を全部その場で固定する / 戻す（PHYSICS。
    // 制御器の scene:freeze）。速度は 0 になる。設計値は変えず、シミュレートの開始・停止・Reset で
    // 設計の固定状態へ戻る（イベントの SetFixed と同じ記録 = graphRt_.fixedTouched）。
    void freezeDynamicBodies(bool frozen);
    bool takeResetRequest() { return resetRequested_.exchange(false); }
    // アプリの終了の頼み（制御器の app:quit）。終えるのは main の描画ループ（Window / OpenXR
    // モードだけ。web モードでは断る）。
    void requestQuit() { quitRequested_.store(true); }
    bool takeQuitRequest() { return quitRequested_.exchange(false); }
    // 表の CSV を選ぶダイアログの頼み（制御器の table:<名前>.open とイベントの appControl）。開くのは
    // main の描画ループ。"*" = どの表に読むかもダイアログで選ばせる。
    void requestTableDialog(const std::string& table);
    bool takeTableDialogRequest(std::string& table);


    // マウスの入力 1 回ぶん（ブラウザ・Window の窓が送る `mouse` コマンド）。量はどちらも
    // 画面の px で、ホイールは 1 刻み = kWheelPxPerNotch px の縦の移動として持つ（カメラの
    // アクションが種類を問わず同じ量を使えるように）。
    struct InputEvent {
        bool wheel = false;
        int button = -1;  // 0 = 左、1 = 中、2 = 右（ホイールは -1）
        bool ctrl = false, shift = false, alt = false;
        double dx = 0.0, dy = 0.0;  // px（右 / 下が正。ホイールは手前へ回すと正）
    };
    static constexpr double kWheelPxPerNotch = 100.0;
    // シミュレート中のマウスの入力を、付いているイベントアセットの OnMouseDrag / OnWheel へ
    // 流してその場で評価する（INPUT スレッド。物理のステップを待たない = 一時停止中も効く）。
    // 動くのは入力の量でカメラを動かすアクション（CameraRotate / Pan / Zoom）だけ。
    // どれかのトリガーが発火したら true。
    bool runInputEvents(std::size_t camIndex, const InputEvent& ev);

    PhysicsWorld& physics() { return physics_; }
    // 直前のステップの接触（物理スレッド専用。updateContactStats が取った一覧）。
    const std::vector<ContactInfo>& stepContacts() const { return stepContacts_; }
    wizengine::Renderer& renderer() { return renderer_; }

    // オブジェクト一覧へのアクセス。ロックは取らない: 物理スレッド（唯一の
    // 書き手）と、applyToRenderer の中（既にロック済み）から呼ぶこと。
    // それ以外のスレッドは lockObjects() を先に取る。
    std::size_t objectCount() const { return boxes_.size(); }
    GameObject& object(std::size_t i) { return boxes_[i]; }
    bool objectAlive(std::size_t i) const {
        return i < boxes_.size() && boxes_[i].alive;
    }
    // オブジェクトの一覧を空にした回数（シーンの読込・全消し = compactObjects）。番号で
    // 物の実行状態を覚えている係は、これが変わったら覚えを全部捨てる: 番号が 0 から
    // 振り直されるので、同じ番号の別の物を前の物の続きとして扱わないため。
    // 書くのは物理スレッド（オブジェクト一覧のロックの下）、読むのは物理スレッドと
    // applyToRenderer の中。
    std::uint64_t objectsEpoch() const { return objectsEpoch_; }
    [[nodiscard]] std::unique_lock<std::mutex> lockObjects() {
        return std::unique_lock<std::mutex>(objectsMutex_);
    }

    // desc.mesh（アセット名）→ meshes_ の番号。-1 = 無い（球で描く）。
    // ロックは取らない（物理スレッド、または applyToRenderer の中から）。
    int meshIndexFor(const std::string& name) const;
    // RENDER スレッド用: メッシュアセットの Renderer モデル番号。最初に使う
    // ときに読み込む（syncRenderables と同じ）。読めなければ kInvalidId。
    std::size_t meshModelId(int meshIndex);
    double meshScale(int meshIndex) const;
    // PHYSICS スレッド用: メッシュの当たり判定（collision = Model なら凸包、Trimesh なら
    // 三角形。どちらも外接箱は同じ）の外接箱の半寸法 (m、メッシュの座標軸)。空気抵抗が
    // 投影面積を出すのに使う。読めなければ false（呼び出し側は球で近似する）。
    bool meshHalfExtents(int meshIndex, bool trimesh, wizengine::editor::Vec3d& half);
    // PHYSICS スレッド用: メッシュの三角形（collision = Trimesh のボディと同じ頂点 =
    // 頂点の原点がボディの原点）。水の浮力が沈んだ体積を出すのに使う。読めなければ nullptr。
    const wizengine::CollisionTriangles* meshTriangles(int meshIndex) {
        return meshTrimesh(meshIndex);
    }

    // ---- 空気（<option density atmosphere temperature humidity pressure altitude wind ...>）--
    // いまの空気 = 文書の設定 + 制御器（スクリプト）がこのステップに書いた値（air:<量>）。
    // どのスレッドからでも呼べる（文書は EditorState のロック、上書きは airMutex_）。
    // 上書きはシミュレート中で、書いたときと同じ世代（runGeneration）のときだけ効く
    // = 止める・Reset で文書の値へ戻る。
    wizengine::fluid::AirState airNow();
    // PHYSICS スレッド（ControlComponent）: このステップの上書き。毎ステップ作り直して
    // 渡す（書く制御器が無くなれば空 = 文書の値）。積分の前、空気を使う係（流体・車両）
    // より先に呼ぶ。
    void setAirOverride(const wizengine::fluid::AirOverride& ov);
    // /scene の "air"（いまの空気。シミュレート中はスクリプトの上書き込み）。
    nlohmann::json airJson();

    // ---- 重力場の上書き（制御器の gravity:<量>）------------------------------------
    // PHYSICS スレッド（ControlComponent）: このステップに書いた中心・強さ（v は cx cy cz
    // strength の順、NaN = 書いていない）。毎ステップ渡す（書く制御器が無くなれば全部 NaN =
    // 文書の値）。種類は文書の gravityfield のまま。前に物理へ渡した場と同じなら何もしない。
    void setGravityOverride(const double v[4]);
    // PHYSICS スレッド: いまの場の値（cx cy cz strength。文書 + 最後に渡した上書き）。
    double gravityFieldNow(int index) const;

    // ---- オーディオ（scene/SceneAudio.cpp。Unity の AudioSource / AudioListener）------
    // 音を作るのはサーバー（audio/AudioMixer、音声のスレッド）。ここは「何を・いつ・どこで」を
    // 持つだけ: 設計値は EditorState（audioSources / audioListener）、実行中の指示
    // （Play / Stop の回数・制御器の音量と高さの上書き）は audioMutex_ の下の audioRt_。
    // 指示は世代（runGeneration）ごとで、開始・停止・Reset で全部捨てる。
    // どれもどのスレッドからでも呼べる（audioMutex_ は末端のロック）。
    // 音源 source（文書の番号）を鳴らす / 止める。loop の音源は鳴っていれば鳴らし
    // 直さない（ミキサー = audio/AudioMixer の判断）、loop でない音源は重ねて鳴らす（PlayOneShot）。
    // simTime = 鳴らした瞬間のシミュレーション時刻（物理の時計 = physicsSimTime）。渡すと
    // ミキサーが音の頭を出力のサンプル位置へ割り付ける（描画のフレームより細かい間隔で
    // 鳴らしても並びが崩れない = エンジンの点火）。NaN = 時刻なし（次のフレームですぐ鳴らす）。
    void audioPlay(int source, double simTime = std::numeric_limits<double>::quiet_NaN());
    void audioStop(int source);
    // オブジェクト object に付いている音源（name が空なら全部、あれば名前が一致する物）。
    // object が -1 なら名前で全部の音源から引く（イベントのノードの playAudio / stopAudio）。
    void audioPlayOn(int object, const std::string& name, bool play,
                     double simTime = std::numeric_limits<double>::quiet_NaN());
    // 制御器の上書き（audio:<名前>.volume / .pitch）。NaN = 上書きしない（設計値）。
    // そのステップに書いた値だけを毎ステップ渡す。
    void setAudioOverride(int source, double volume, double pitch);
    // このフレームに描いた状態の音（RENDER スレッド。applyToRenderer とカメラを当てた
    // 後に、カメラ = ページごとに呼ぶ）: 耳（そのページのカメラか付け先）の姿勢、音源の
    // ワールド位置（描いた姿勢 = renderPoses_）・設計値と Play / Stop の回数。
    // audio/AudioOutput がミキサーへ渡す。一時停止は呼び手（main）が足す。
    void buildAudioFrame(std::size_t cameraIndex, wizengine::audio::AudioFrame& out);
    // /scene の "audio"（Inspector と World タブの欄・assets/ の音のファイルの一覧）。
    nlohmann::json audioSceneJson();
    // edit.audio.add / set / remove・edit.audiolistener。PHYSICS（Op）。
    void applyAudioOp(const std::string& kind, const nlohmann::json& args);

    // ---- プレハブの部品の編集（PHYSICS thread、ギズモから）------------------
    // 対象はプレハブ編集モードのオブジェクト（EditorState::prefabEditObject）
    // に付いているプレハブの部品。ワールド座標を受け、親フレーム（車体 /
    // ソケット）のローカルへ直して書く。
    void movePart(int part, double x, double y, double z);
    // 回転はワールドの四元数（w, x, y, z）で受ける。
    void rotatePartWorld(int part, double qw, double qx, double qy, double qz);
    void resizePart(int part, double sx, double sy, double sz);
    // 構造編集モードのノードをワールド座標の点へ（PHYSICS、ギズモから。SceneNodeBeam.cpp）。
    void moveNodeBeamNode(int node, double x, double y, double z);

    // このフレームに描くオブジェクトの姿勢（RENDER スレッド専用。onRender の
    // 中で車輪など「オブジェクトに付いた見た目」を、描かれる車体と同じ姿勢
    // から組むための口）。シミュレート中は物理の 2 フレームの間を補間した
    // もの（buildRenderFrame）。applyToRenderer の先頭で作るので、ロックは
    // 取らない。無ければ false。
    bool latestPose(std::size_t index, BodyTransform& out) const;
    // このフレームの補間係数（RENDER スレッド専用）。0〜1 = 前回の物理
    // フレーム → 今回の間、負 = 補間していない（最新の姿勢をそのまま描く）。
    // 物理とは別に描画用の値を持つ部品（VehicleComponent の車輪）が、車体と
    // 同じ割合で補間するために読む。
    double renderAlpha() const { return renderAlpha_; }
    // このフレームで描かない物か（RENDER スレッド専用）。シミュレート中に休ませた
    // 物（約束 v22）。本体の形と同じく、プレハブの部品もこれを見て隠す。
    bool renderHidden(std::size_t index) const {
        return index < renderHidden_.size() && renderHidden_[index] != 0;
    }
    // このフレームが描くシミュレーション時刻（RENDER スレッド専用。補間した
    // 姿勢と同じ時刻 = 前回と今回の物理フレームの間を renderAlpha で分けた値。
    // 補間していないときは最新のフレームの時刻）。見た目だけの粒子の年齢を
    // 物理の時計で数えるため（EffectsComponent）。
    double renderSimTime() const { return renderSimTime_; }
    // このフレームに描く流体粒子の位置（RENDER スレッド専用。3 個で 1 粒子、
    // 補間済み）。シミュレート中に流体の実体があるときだけ非 null。エディタでは
    // null = 描く側（FluidComponent）が文書の配置を描く。
    const std::vector<float>* renderFluid() const {
        return renderFluid_.empty() || renderFluid_[0].empty() ? nullptr : &renderFluid_[0];
    }
    // 物理スレッドが進めているシミュレーション時刻（PHYSICS スレッド専用。
    // 呼ばれたステップの始まりの時刻）。
    double physicsSimTime() const { return simClock_; }
    // 時間の速さ = 実時間 1 秒に進めるシミュレーション時間（0.01〜1。スロー
    // モーション）。物理ループ（main.cpp）が毎パス PhysicsTuning から写す。
    // 描画の補間（1 パスを何秒の実時間で描くか）とカメラの注文の保持時間が
    // これで伸びる = 0.01 倍でも物の動きが滑らかで、追従カメラが外れない。
    void setTimeScale(double s) { timeScale_.store(s); }
    double timeScale() const { return timeScale_.load(); }
    // 一時停止（⏸ Pause）しているか。物理ループ（main.cpp）がシミュレート中の毎パス
    // PhysicsTuning から写す。持ち主は UiState（止まっている間のボタンのクリックを捨てる）で、
    // Scene は渡すだけ。
    void setPaused(bool paused) { ui_.setPaused(paused); }

    // Whiten strength for a grabbed object (kSelectedWhiten in SceneConfig.h).
    float selectedWhiten() const;
    // Highlight colour of the given camera's selection (cameraColors() in
    // SceneConfig.h).
    filament::math::float3 cameraColor(std::size_t cameraIndex) const;

    // JSON for the sidebar hierarchy, from the point of view of one camera:
    // cameras (with colours and who selected what), the lights, the objects,
    // and - new with the editor - the mode, the joints and the sim settings.
    // Called from the HTTP thread.
    // extend（あれば）: 文字列へ書き出す直前に、一覧のロックの外で呼ぶ。呼び手が自分の項目
    // （paths / busy / ai / control など）を足す口 = 書き出した文字列を解析し直さずに済む。
    // "ui" は足さない（最後に書き出し済みの文字列を差し込む）。
    std::string hierarchyJson(std::size_t cameraIndex,
                              const std::function<void(nlohmann::json&)>& extend = {});

    void build();

    // ---- モードと編集 ----------------------------------------------------
    EditorState& editor() { return editor_; }
    // UI の状態（Canvas・共用 UI・フォントの設計値。UiState が唯一の持ち主）。
    wizengine::UiState& ui() { return ui_; }
    const wizengine::UiState& ui() const { return ui_; }
    wizengine::editor::AppMode mode() const { return editor_.mode(); }
    // エディタ操作（モード切替・配置・ギズモ・ジョイント・保存/読込）を
    // 受け付けるカメラ。SceneSystemConfig::editorCamera（既定 0）。
    std::size_t editorCamera() const;
    // カメラ cam のページからエディタの選択・編集を受け付けるか（唯一の定義）:
    // エディタモード × エディタカメラ。サイドバーのクリック（select.*）もビューの
    // pick（UI の当たり判定など）もこれで判定する。どのスレッドからでも（atomic だけ）。
    bool editsFrom(std::size_t cam) const;
    // カメラ cam のページから UI（Canvas と要素）の選択・編集を受け付けるか（唯一の定義）:
    // editsFrom に加えて、プレハブ編集中でないこと（その間に選べるのは部品だけ）。
    // INPUT（select.ui・edit.ui.*・後の pick / drag）と PHYSICS（ui.* の Op を当てる
    // とき）の両方がこれで判定する。atomic だけを読む。
    bool editsUiFrom(std::size_t cam) const;
    // エディタ選択（ライト・カメラ・地面・テレイン・UI など）を立てる口: カメラ cam の
    // オブジェクト選択（BoxController）を外してから setSel する（両方が同時に立つと
    // ギズモと Inspector の対象が曖昧になるため = 排他）。sub は UI の要素の id
    // （他の種類は -1）。対象が今もあるかは呼び手が確かめる。atomic だけを書く。
    void setEditorSel(std::size_t cam, EditorState::SelKind kind, int index, int sub = -1);

    // PHYSICS thread: エディタモードの1パス（積分しない）。
    void stepEditor(double dt);
    // PHYSICS thread: 溜まっている編集操作とモード切替要求を処理する。
    // 両モードの先頭で呼ぶ（エディタ中しか編集できない、では不便なので
    // シミュレート中の設定変更もここを通る）。
    void applyPendingEdits();
    // PHYSICS thread: 掴んだオブジェクトをその位置へ「置き直す」。
    // エディタモードのドラッグ操作とギズモから呼ばれる。
    void moveObject(std::size_t index, double x, double y, double z);
    // 同上、姿勢（オイラー角・度）と寸法。寸法だけは剛体の作り直しが要るので
    // physDirty を立てるだけにして、シミュレート開始時にまとめて反映する。
    void rotateObject(std::size_t index, double rx, double ry, double rz);
    void resizeObject(std::size_t index, double sx, double sy, double sz);

    // ---- ライト・カメラの編集（PHYSICS thread）----------------------------
    // ライトは設計値を書き換えるだけ（実体への反映は syncLights）。カメラは
    // CameraObject の atomic を書くので即座に効く。
    std::size_t createLight(const wizengine::editor::LightDesc& desc);
    void destroyLight(std::size_t index);
    void moveLight(std::size_t index, double x, double y, double z);
    void rotateLight(std::size_t index, double rx, double ry, double rz);
    // カメラの平行移動（視点をこの位置へ、向き・距離は保つ）と、その場での
    // 向き変え（pitch/yaw 度。orbit 表現なのでロールは無い）。
    void moveCamera(std::size_t index, double x, double y, double z);
    void rotateCamera(std::size_t index, double pitchDeg, double yawDeg);
    // カメラの編集用の姿勢表現（位置 = 視点、回転 = pitch/yaw 度、Z は常に 0）。
    // UI の数字・ギズモ・camera.set がこの 1 つの表現で揃う。CameraObject は
    // atomic なのでどのスレッドから読んでもよい。
    void cameraEditPose(std::size_t index, wizengine::editor::Vec3d& pos,
                        wizengine::editor::Vec3d& rot) const;
    // カメラ 1 台の文書の値（オービット / XR）と、その逆。番号の付け替えは呼び手。
    // SceneXr.cpp。どのスレッドからでも（CameraObject は atomic + 末端のロック）。
    wizengine::editor::CameraPose cameraPose(std::size_t index) const;
    void applyCameraPose(std::size_t index, const wizengine::editor::CameraPose& p);
    // XR カメラの編集（edit.camera.set の xr。PHYSICS / Op）。enabled でオービット ⇄ XR を
    // 切り替え（今の視点を保つ）、capture で今歩いている位置を設計にする、残りは
    // RigDesc の部分更新と body（載る物）。
    void editXrCamera(std::size_t index, const nlohmann::json& xr);
    // OpenXR モード（HMD）で見るカメラを決める（SceneXr.cpp）: 最初の有効な XR カメラ、
    // 無ければカメラ 0 を XR カメラにする（足元を地面の高さへ。文書は書き換えない）。
    // そのカメラだけリグの当たり判定を切る。main が起動時に 1 回呼び、以後はイベントで
    // シーンを切り替えたとき（SceneSwitch.cpp）に Scene が呼び直す = HMD は新しいシーンの
    // XR カメラへ移る。起動時（スレッドの前）と PHYSICS スレッドから。
    std::size_t ensureHmdCamera();
    // HMD で見ているカメラの番号（どのスレッドからでも。RENDER が毎フレーム読む）。
    std::size_t hmdCamera() const { return hmdCamera_.load(); }
    // HMD の位置合わせ（CameraObject::xrRecenter）を頼む。エンジンは自分からは頼まない =
    // いつ合わせるかはシーンが決める: イベントのアクション xrRecenter（🥽）と制御器の
    // アクチュエータ xr:recenter。どのスレッドからでも（回数を 1 進めるだけ）。
    void requestHmdRecenter() { hmdRecenter_.fetch_add(1); }
    // 頼んだ回数。OpenXR のループ（main.cpp・XR ビューアの EngineApp）が前回と違う値を
    // 見たら、次に描くフレームで今の頭を HMD のカメラのリグへ合わせる。
    std::uint64_t hmdRecenterSerial() const { return hmdRecenter_.load(); }

    // シーン文書（オブジェクト・ジョイント・ライト・カメラ・イベント・設定）。
    // これが保存される中身そのもので、XML と 1 対 1 に対応する
    // （SceneDocument.h）。オブジェクト一覧のロックを自分で取るので、
    // PHYSICS スレッド（保存）からも HTTP スレッド（/scene.xml）からも呼べる。
    wizengine::editor::SceneDocument document();
    // 同じものを XML テキストにしたもの。保存されるファイルの中身と同じ。
    std::string documentXml();

    void stepPhysics(double dt);
    // PHYSICS thread: 物理の 1 パス（サブステップと取り戻しのぶん全部）を
    // 回し終えたら呼ぶ。最新の姿勢を描画補間用のフレームとして公開する
    // （前回のフレームと合わせて、描画はその間を補間する）。
    void endPhysicsPass();
    // PHYSICS thread: 一時停止中で 1 ステップも進めなかったパス（部品の onPhysicsPaused）。
    void pausedPhysicsPass();
    // PHYSICS thread: 1 ステップも進めなかったパス（一時停止・スローモーションの合間）のキーとボタン。
    // 物理を触らないアクション（再開・Reset・カメラなど。editor::nodeRunsIdle）だけをその場で動かす。
    void runIdleInput();
    // Re-drop the boxes (browser Reset / R key).
    // Integration substeps per physics update (perf/stability trade-off).
    int substeps() const;
    int solverIterations() const;
    // Physics updates per second - independent of the render frame rate.
    int physicsHz() const;
    double collisionEnvelope() const;
    // PHYSICS スレッド: シーン設定のエンベロープを PhysicsWorld へ渡す（applySimSettings と、
    // ブラウザで変えたときの物理ループから）。Chrono は形を作るときの値を物ごとに覚えるので、
    // 前と違う値なら「今ある物は古い」と印を付け、次のシミュレート開始か Reset で系ごと
    // 作り直す（走っている途中では形を差し替えない）。
    void applyCollisionEnvelope();
    double contactRecovery() const;
    // Stop stepping and rendering while no browser is watching (web mode only).
    bool idleWhenUnwatched() const;
    // エディタ機能を使えるか（SceneSystemConfig::editorEnabled。Window モードは false）。
    bool editorEnabled() const;
    // ジョイントの線を描いてよいか（config.json の window.jointLines。Window / OpenXR モード）。
    // false ならシーンの設定に関わらず描かない。スレッドを起こす前に 1 回だけ呼ぶ。
    void setJointLinesAllowed(bool on) { jointLinesAllowed_ = on; }
    void reset();
    void applyToRenderer();

private:
    // 板 1 枚をカメラ 1 台の 1 回の読みから見た物（板の上の設計の座標 → 映像の上の overlay の
    // 座標・奥行き。SceneUiPlane.cpp の選択枠の写しとつまみの大きさが使う）。
    struct PlateView {
        scenemath::Basis basis;
        wizengine::ui::CanvasPlane plane;
        double designHeight = 0.0, fov = 0.0, aspect = 1.0;
        wizengine::ui::Rect overlay;
        // 設計の点 (x, y) → overlay の座標。カメラの後ろなら false。
        bool toOverlay(double x, double y, double& ox, double& oy) const;
        // 設計の点 (x, y) のカメラからの奥行き（m。前向きが正）。
        double depth(double x, double y) const;
    };
    // overlay = 写す先の overlay の Canvas（投影の縦横比は cameraRay と同じ renderer_.aspect()）。
    // カメラが退化・板が作れなければ false。
    bool plateView(const wizengine::ui::CanvasDesc& desc, std::size_t cameraIndex,
                   const wizengine::ui::Rect& overlay, PlateView& out) const;

    // copy body poses into latestPoses_ (thread-safe)。cut = true は「連続した
    // 動きではない」更新（置き直し・読込・モード切替・Reset など、物理の
    // ステップ以外から呼ぶもの全部）で、描画はそこを補間でつながない。
    void snapshot(bool cut = true);
    // RENDER thread: このフレームに描く姿勢（renderPoses_ など）を作る。
    void buildRenderFrame();

    // ---- エディタの実装（すべて PHYSICS スレッド）------------------------
    void enterMode(wizengine::editor::AppMode target);
    // enterMode の中身: シミュレートを始める手順（系の切り替え・作り直し・設計の姿勢へ・
    // ジョイント / ケーブル / 流体粒子）と、止める手順（外して設計の姿勢へ）。モードは
    // 変えない。イベントのシーンの切り替え（SceneSwitch.cpp）も同じ手順を通す。
    void beginSimulationRun();
    void endSimulationRun();

    // ---- イベントでのシーンの切り替え（LoadScene。SceneSwitch.cpp）-------------
    // Unity の SceneManager.LoadScene + Play モード: シミュレート中に読み込んだシーンで
    // 走らせ直し、止めた（エディタへ戻った）・Reset したら切り替える前のシーンへ戻る。
    // フェード（暗転）の指定。on = 使う、seconds = 暗くなるまでの秒数（明けるのも同じ）、
    // 色はリニア。
    struct SceneFadeSpec {
        bool on = false;
        double seconds = 0.5;
        float r = 0.0f, g = 0.0f, b = 0.0f;
    };
    // 頼む（runGraphAction）。そのステップの終わりに stepPhysics が startSceneSwitch で
    // 受ける（イベントの実行中に一覧を作り直さない）。空 = 今のシーンを読み直す。
    void requestSceneSwitch(const std::string& name, const SceneFadeSpec& fade);
    // 頼まれた切り替えを受ける: 読めることを確かめ、フェードが無ければその場で切り替え、
    // あれば暗くし始める（切り替えは advanceSceneFade）。
    void startSceneSwitch();
    // フェードを 1 ステップ進める（stepPhysics の終わり、毎ステップ）: 暗くなりきって
    // 画面が塗りつぶされたら切り替え、明けきったら終える。
    void advanceSceneFade();
    // 読み込んだ文書で走らせ直す（戻り先を写す → 読む → 始め直す）。断ったら false。
    bool switchSceneTo(const std::string& name, const wizengine::editor::SceneDocument& doc,
                       std::size_t warnCount);
    // 頼まれた切り替えとフェードを捨てる（停止・Reset・利用者の読込 / 全消し）。暗さは
    // その場で 0 に戻る（次の snapshot が公開する）。
    void cancelSceneTransition();
    // シミュレーション時刻 t のフェードの暗さ（0 = 無し .. 1 = 塗りつぶし）。PHYSICS。
    double sceneFadeLevel(double t) const;
    // 切り替える前のシーンへ戻す（停止と Reset）。戻ったら true。モードは変えない
    // （シミュレート中なら読込がジョイントを張る = 呼び手が始め直す / 外す）。
    bool restoreSwitchedScene();
    void applyEditorOp(const EditorState::Op& op);
    // applyEditorOp の "terrain" 分岐の中身（edit.terrain、SceneTerrainEdit.cpp）。
    // ファイルの分岐（applyTerrainFileOp）のあと、generate / undo / enabled(+name) /
    // 部分更新。
    void applyTerrainOp(const EditorState::Op& op);
    // edit.terrain のファイルを扱う分岐（refresh / rename / delete / open /
    // duplicate / new / import / export）。扱ったら true。
    bool applyTerrainFileOp(const nlohmann::json& a);
    // 設計値からオブジェクトを1個作る。番号を返す。
    std::size_t createObject(const wizengine::editor::BodyDesc& desc);
    // プレハブ編集モードのオブジェクトに付いているプレハブ名（無ければ空）。
    std::string editingPrefabName() const;
    // 構造編集モードのオブジェクトに付いているノード＆ビーム構造の名前（無ければ空）。
    std::string editingNodeBeamName() const;
    // edit.nodebeam.*（SceneNodeBeam.cpp）。扱ったら true。
    bool applyNodeBeamOp(const EditorState::Op& op);
    // /scene の nodebeams と nodebeamEdit（HTTP thread、オブジェクト一覧のロックの中）。
    void nodeBeamJson(nlohmann::json& j) const;

    // メッシュの凸包（最初に使うときに読み込む）。nullptr = 読めない。
    const std::vector<chrono::ChVector3d>* meshHull(int meshIndex);
    // メッシュの三角形（同上。collision="trimesh" 用）。
    const wizengine::CollisionTriangles* meshTrimesh(int meshIndex);
    // メッシュのプリミティブごとの凸包の点（同上。parts="true" 用）。
    const std::vector<std::vector<chrono::ChVector3d>>* meshParts(int meshIndex);
    // 設計値から Chrono のボディを 1 個（createObject / rebuildBody 共通）。
    // ソフトボディ（desc.hasSoft）なら粒子の格子を作り、その設計図を lattice
    // へ返す（剛体なら nullptr）。戻り値は physId（ソフトなら代表番号）。
    // 固定の持ち主の collide 部品は別の固定ボディ（children に番号）、動く
    // 持ち主のものは本体の複合形状になる。
    // hullCenter は凸包で当たるとき Chrono が寄せた体積重心（ボディ座標、m。
    // それ以外は 0）。RENDER スレッドが見た目を同じだけ逆にずらして重ねる。
    std::size_t createBody(
        const wizengine::editor::BodyDesc& desc, int meshIndex,
        std::shared_ptr<const wizengine::softlattice::Lattice>& lattice,
        std::vector<std::size_t>& children,
        wizengine::editor::Vec3d& hullCenter);
    // プレハブの collide 部品を Chrono の追加形状（複合形状）に直す（createBody 用）。
    std::vector<PhysicsWorld::ExtraShape> collisionShapes(
        const wizengine::editor::BodyDesc& desc) const;
    // プレハブの collide 部品が変わったら、それを付けている物の当たり形状を
    // 作り直す（エディタ中は physDirty だけ、シミュレート中は即 rebuildBody）。
    void markPrefabUsersDirty(const std::string& prefab);
    void destroyObject(std::size_t index);
    // 「下に置く」（edit.drop、SceneDrop.cpp）: 真下の面（物・地面・テレイン）にぴったり載せる。
    void dropObject(std::size_t index);
    std::vector<wizengine::drop::Shape> dropShapes(std::size_t index, bool mover);
    // 形・大きさ・質量が変わったオブジェクトの Chrono ボディを作り直す。
    // physDirty が立っているものだけが対象。
    void rebuildBody(std::size_t index);
    // 別ボディの部品（childPhysIds）を持ち主の今の姿勢へ作り直す。
    void rebuildChildren(std::size_t index);
    // 文書のジョイントを Chrono に作り直す（シミュレート開始時）。
    void buildJoints();
    // 直前のステップの反力・破断を jointStats_ へ（stepPhysics から）。
    void updateJointStats();
    // 直前のステップの接触を contactStats_ へ（stepPhysics から）。collect が
    // false なら空にするだけ（止めたとき。古い接触を残さない）。
    void updateContactStats(bool collect);
    // ジョイントを 1 本消したあとの後始末: それを指すノードを消し、後ろの
    // 番号を指すノードを 1 つ前へずらす（ジョイントは番号で参照するため）。
    void pruneJointNodes(int removedIndex);

    // ---- バックエンド・ケーブル・モーダル（PHYSICS スレッド）---------------
    // 文書が要求するバックエンドと接触の解き方。reason には Core を要する
    // 理由、または規模で Multicore を選んだ理由（英語、ログ用）。
    PhysicsBackend requiredBackend(ContactMethod& contact, std::string& reason);
    // 要求と今の系が違えば作り直す（rebuildPhysicsWorld）。作り直したら true
    // （そのときはテレインの当たり判定も組み直し済み）。
    bool syncBackend();
    // 系をまるごと作り直し、地面・全オブジェクト（設計値から）・シミュレート
    // 中ならジョイントとケーブルも組み直す。
    // restartRun = false のときは、シミュレート中でもジョイント・ケーブル・流体粒子を
    // 張り直さない（読込の途中で名簿だけ空にする compactObjects 用。張るのは読込の後半）。
    void rebuildPhysicsWorld(PhysicsBackend backend, ContactMethod contact,
                             bool restartRun = true);
    // 全部消した後（読込・全消し）に、消えた物の席を一覧から外す。席は番号を詰めない
    // ために残す約束（destroyObject）だが、全部が消えたなら指す相手は残っていない。
    // 残すと読み直すたびに一覧と物理の名簿が伸び、毎ステップの処理が重くなった。
    // 描画の実体はここでは消せない（Filament を触れるのは RENDER）ので
    // retiredShapes_ / retiredLights_ に預け、syncRenderables / syncLights が片付ける。
    // 物理の名簿は系の作り直しで空にする。生きている物が残っていれば何もしない。
    void compactObjects();
    // ライトの版（全部消した後だけ。生きているライトが残っていれば何もしない）。
    void compactLights();
    // 許容差・接触設定・転がり摩擦（SceneConfig の定数）を PhysicsWorld へ。
    // build と rebuildPhysicsWorld から。
    void configurePhysicsDefaults();
    double envelopeApplied_ = 0.0;  // 最後に PhysicsWorld へ渡したエンベロープ (m)
    bool envelopeStale_ = false;    // 前のエンベロープで作った物が残っている
    // 文書のケーブルを Chrono の FEA に作り直す / 捨てる（ジョイントと同じ
    // タイミング: シミュレート開始と停止）。
    void buildCables();
    void removeAllCables();
    // 文書の流体粒子（<fluid>）を Chrono::Multicore の流体コンテナに作る。
    // シミュレート開始（と、その最中の系の作り直し）で呼ぶ。外す口は無いので、
    // 前の開始で作った粒子が系に残っていたら、開始の前に系ごと作り直す（enterMode）。
    // 作れなかった理由は fluidStatus（/scene）とステータスへ。
    void buildFluid();
    // Reset で流体粒子を最初に戻す（PHYSICS、シミュレート中だけ）。設計が作ったときの
    // ままなら粒子をその場で書き戻す（PhysicsWorld::resetFluid）。シミュレート中に
    // 流体を足した / 外した / 設定を変えたなら、開始と同じく系ごと作り直す。
    // 戻り値 true = 系ごと作り直した（作り直しが置き直し・ジョイント・snapshot まで
    // 済ませているので、呼び手 reset はそこで終える）。
    bool resetFluid();
    // edit.water / edit.fluid（部分更新。"present": false で節ごと外す）。PHYSICS。
    void applyWaterOp(const nlohmann::json& args);
    // アセットパネルのフォルダの操作（edit.asset.mkdir / move / rename。SceneAssetFolders.cpp）。
    // 本当のファイルを動かし、assets/ の中の参照と開いているシーンの参照を書き換える。
    void applyAssetFolderOp(const std::string& kind, const nlohmann::json& args);
    // 保存していないグローバルの資産（共通イベント・計算式・プレハブ・ノード＆ビーム構造）の
    // 編集があるか（シーンを読み直すと消えるので、読み直す前に確かめる）。
    bool libraryEditsPending();
    void applyFluidOp(const nlohmann::json& args);
    // /scene の water・fluid・fluidStatus（どのスレッドからでも。EditorState と
    // poseMutex_ のロックを順に取る）。
    nlohmann::json fluidJson();
    // <option modal="N">: 固有振動数を求めてログと /scene に出す。
    void runModalAnalysis();
    // RENDER thread: ケーブルの見た目（円柱の連なり）を作り、節点の
    // スナップショット（無ければ設計値の直線）に沿って置く。
    void syncCables();
    // 文書の中身を今のシーンへ**足す**（URDF などの取込。loadDocument は
    // 置き換え）。ボディ・ジョイント・ケーブル・メッシュ・プレハブが対象。
    // 戻り値 = 取込の注意（ステータスの末尾に足す日本語。読めない共用 UI の件数など。
    // 無ければ空）。
    std::string appendDocument(const wizengine::editor::SceneDocument& doc);
    // names の仮の箱（AI が置いた普通の箱）の形を doc の唯一のボディに入れ替える。名前・
    // 向き・固定・ジョイントなどは箱のまま。どれか 1 つでも入れ替えられなければ何も
    // 変えず、理由（日本語）を返す。空 = できた。
    std::string replacePlaceholders(const wizengine::editor::SceneDocument& doc,
                                    const std::vector<std::string>& names);

    // ---- イベントグラフの実行（PHYSICS スレッド）--------------------------
    // シミュレートの 1 サブステップごとに、**付いているイベントアセット**の
    // トリガー（衝突・開始・タイマー・掴み）を判定し、ワイヤーで繋がった
    // アクションを実行する。stepPhysics から呼ぶ。
    void runEventGraph(double dt);
    // 実行の文脈。「そのトリガーがどの物に対して起きたか」をアクションへ
    // 渡すためのもので、対象を書いていないノード（target = -1）の既定になる。
    struct GraphContext {
        int self = -1;    // アセットが付いているオブジェクト（-1 = ワールド）
        int object = -1;  // トリガーが指した物（掴んだ物・触れた物）
        std::size_t camera = 0;              // OnGrab: 掴んでいるカメラ
        bool hasPoint = false;               // OnGrab: カーソルの指す点
        double px = 0.0, py = 0.0, pz = 0.0;
        // OnGrab が XR の手から来た: 手が求める向き（四元数）と手の速度・角速度。
        bool hand = false;
        double qw = 1.0, qx = 0.0, qy = 0.0, qz = 0.0;
        double hvx = 0.0, hvy = 0.0, hvz = 0.0;
        double hwx = 0.0, hwy = 0.0, hwz = 0.0;
        // OnUiClick: 押されたボタン（Canvas の番号・要素の id。-1 = 無し）。SetUiProp の
        // target / element を書いていないときの相手。
        int uiCanvas = -1;
        int uiElement = -1;
        // カメラを動かすアクション（cameraRotate など）の step に掛ける量。押した瞬間などの
        // 1 回きりの発火は 1、押している間・毎フレームは前からの実時間（秒）= 1 秒あたり。
        double amount = 1.0;
        bool continuous = false;
        double value = 1.0;     // スティックなどの量（ボタンは 1）。SetVar が掛ける
        bool idleSeen = false;  // ステップの前に runIdleInput が済ませた押し離し
    };
    // 一覧（graphRt_.assets / instances）をエディタの今の版に合わせる。
    void refreshGraph();
    // キー・パッド・HMD のボタンのトリガー（SceneInput.cpp）。in のぶんの文脈を fires へ足す。
    void collectInputTriggers(const wizengine::editor::NodeDesc& node, const GraphContext& base,
                              const StepInput& in, std::vector<GraphContext>& fires) const;
    // ステップの頭で、入力のトリガーから繋いだ SetVar だけを動かす（制御器の前。SceneInput.cpp）。
    void runInputVars();
    void sendVar(const wizengine::editor::NodeDesc& node, const GraphContext& ctx);

    void runAppControl(const wizengine::editor::NodeDesc& node, const GraphContext& ctx);
    void runCameraStep(const wizengine::editor::NodeDesc& node, const GraphContext& ctx);
    // 発火したトリガーから繋がった 1 個のアクションを実行する。
    void runGraphAction(const wizengine::editor::NodeDesc& node,
                        const GraphContext& ctx, double dt);
    // grabPull の XR の手の版（位置 + 向き + 重力ぶん。SceneEvents.cpp）。
    void pullToHand(const wizengine::editor::NodeDesc& node, const GraphContext& ctx,
                    std::size_t obj, double mass, double dt);
    // ---- glTF のモーションの切り替え（PlayAnim / OnAnimEnd。SceneAnimation.cpp）------
    // 終わりは物理の時計とクリップの長さで決める（描画の有無や fps で変わらない）。
    // runEventGraph の先頭: このステップ（終わりの時刻 now）で終わったクリップを集める。
    void beginMotionStep(double now);
    // runEventGraph の終わり: 終わった once のうち、次の PlayAnim が来なかった物を設計の
    // モーションへ戻す（トリガーの後 = つなげたときに待機の姿勢を一瞬も挟まない）。
    void finishMotionStep(double now);
    void playMotion(const wizengine::editor::NodeDesc& node, int object, double now);
    bool motionEndMatches(const wizengine::editor::NodeDesc& node, int owner, int object,
                          const std::string& clip);
    // object のプレハブの glTF の部品が持つ、名前 name のクリップ。clip = 実際のつづり、
    // duration = 持つ部品のうちの最も長い秒数。どの部品も持たなければ false。
    bool motionClip(int object, const std::string& name, std::string& clip, double& duration);
    void pushMotion(int object, const std::string& clip, bool loop, double now, double fade);
    // PlayAnim を使うシーンなら、クリップの長さをここで全部読んでおく（rebuildGraphInstances）。
    void prepareMotions();
    // オブジェクトを対象にするノードの実際の対象番号。番号を書いてあれば
    // それ、書いていなければトリガーが渡してきた物、それも無ければ付いて
    // いる相手（ワールド付けなら -1 = 対象なし）。
    static int graphTarget(const wizengine::editor::NodeDesc& node,
                           const GraphContext& ctx);
    // 付いているアセットの一覧（実行の単位）を作り直す。
    void rebuildGraphInstances();
    // ---- UI のノード（SceneUiEvents.cpp。PHYSICS スレッド）-------------------
    // このステップのボタンのクリックを UiState から取り出す（runEventGraph の先頭で毎ステップ
    // 1 回。取り出さないと積んだ物が上限まで溜まる）。
    void collectUiClicks();
    // このステップのメッセージ（postMessage）を取り出す（runEventGraph の先頭で毎ステップ）。
    void collectMessages();
    // UI のトリガー（OnUiClick）が発火する文脈を fires に足す（ほかの種類は何もしない）。
    void collectUiTriggers(const wizengine::editor::NodeDesc& node, const GraphContext& base,
                           std::vector<GraphContext>& fires);
    // 取り込んだグラフ（graphRt_.assets）の SetUiProp の性質と値を 1 回だけ解いて持つ
    // （graphRt_.ui.compiled。assets を取り直したら呼ぶ）。
    void compileUiNodes();
    // UI のアクション（SetUiProp）を実行する（ほかの種類は何もしない）。
    void runUiAction(const wizengine::editor::NodeDesc& node, const GraphContext& ctx);
    // イベントアセットを既定の構成（マウス操作スクリプト）へ戻す。
    // 節を持たない文書の読み込みと「全消し」で使う - ライトを 1 灯も書かない
    // 文書が初期構成で開くのと同じ扱い（掴んでも動かないシーンで始めない）。
    void resetEventsToDefaults();
    // そのアセットをオブジェクトから全部外す（アセットを消したとき）。
    void detachEventFromObjects(const std::string& name);
    // ---- イベントライブラリ（共通化したイベント。SceneEvents.cpp）------------
    // 中身は assets/events/<名前>.xml（EditorState::eventLibraryFile）が持ち、
    // シーンの XML は <event name file/> で参照する。すべて PHYSICS thread。
    // asset.file の中身を読んで asset の nodes / wires に入れる（名前と file は
    // そのまま）。読めなければ false と英語の reason（中身は空のまま = 参照は
    // 残すので、ファイルを戻して読み直せば元に戻る）。
    bool readSharedEvent(wizengine::editor::EventAssetDesc& asset, std::string& reason);
    // asset の中身を asset.file へ書く。
    bool writeSharedEvent(const wizengine::editor::EventAssetDesc& asset, std::string& reason);
    // 保存: 文書の共通化イベントのうち、ファイルへ書いていない変更があるもの
    // だけを書く（変更の無いものは触らない = 他のシーンの編集を巻き戻さない）。
    // written に書いた名前（空白区切り）。1 つでも書けなければ false。
    bool saveSharedEvents(const wizengine::editor::SceneDocument& doc, std::string& written,
                          std::string& reason);
    // edit.event.share / unshare / import / libdelete / refresh と、
    // event.add の shared。扱ったら true。
    bool applySharedEventOp(const EditorState::Op& op);
    // ---- グローバル（ライブラリ）の計算式・プレハブ・メッシュ（SceneLibrary.cpp）
    // 計算式は assets/formulas/<名前>.xml、プレハブは assets/prefabs/<名前>.xml が
    // 中身を持ち、シーンの XML は file 属性の参照だけ。すべて PHYSICS thread。
    // g.file / d.file の中身を読んで入れる（名前と file はそのまま）。読めれば
    // そのときの中身を変更の目印（libBaseline_）に覚える。プレハブは部品が使う
    // メッシュの宣言を、このシーンに無ければ足す。
    bool readLibraryFormula(wizengine::formula::FormulaGraphDesc& g, std::string& reason);
    bool readLibraryPrefab(wizengine::editor::PrefabDesc& d, std::string& reason);
    // 読込: file のあるものの中身をライブラリから入れる（読めなければ空のまま
    // 参照を残し、missing を数える）。
    void resolveLibraryAssets(std::vector<wizengine::formula::FormulaGraphDesc>& formulas,
                              std::vector<wizengine::editor::PrefabDesc>& prefabs,
                              std::size_t& missing);
    // 保存: グローバルの計算式・プレハブ・共用 UI のうち、読んだとき / 書いたときから
    // 中身が変わったものだけをファイルへ書く。written に書いた名前。
    bool saveLibraryAssets(const wizengine::editor::SceneDocument& doc, std::string& written,
                           std::string& reason);
    // edit.lib.share / unshare / import / delete / refresh（kind = event / formula /
    // prefab / ui。ui の部品は scene/UiLibraryOps）と edit.mesh.add。扱ったら true。
    bool applyLibraryOp(const EditorState::Op& op);
    // 種類ごとに違うところの関数の組（applyLibraryOp が 1 つ選んで判断の流れ =
    // scene/LibraryFlow に渡す。UI の組は uilibrary::libraryKind）。
    wizengine::LibraryKind formulaLibraryKind();
    wizengine::LibraryKind prefabLibraryKind();
    wizengine::LibraryKind nodeBeamLibraryKind();
    // グローバルのノード＆ビーム構造（assets/nodebeams/<名前>.xml）を読む・中身を入れる。
    bool readLibraryNodeBeam(wizengine::nodebeam::NodeBeamDesc& d, std::string& reason);
    void resolveNodeBeamAssets(std::vector<wizengine::nodebeam::NodeBeamDesc>& list,
                               std::size_t& missing);
    void addMeshDeclaration(const nlohmann::json& args);
    std::vector<wizengine::editor::MeshAssetDesc> meshDescs();
    // 実行状態（タイマー・接触の記憶・発火カウント）と、アクションが加えた
    // 実行時の上書き（色・ライト・固定）を捨てて設計値へ戻す。
    // シミュレートの開始・停止・Reset で呼ぶ。
    void resetGraphRuntime();
    // 消えた対象（オブジェクト / ライト / カメラ / Canvas）を参照するノードを掃除する。
    // 対象そのものが消えたノードは削除、OnCollision の相手フィルタだけが
    // 消えた場合は「何でも」(-2) に戻す。ジョイントの掃除と同じ流儀。
    void pruneGraphForRemoved(wizengine::editor::NodeTargetKind kind, int index);

    // 置いた場所へ全部戻す（シミュレート停止時と Reset）。
    void restoreAuthoredPoses();
    // シミュレート設定を PhysicsWorld へ流し込む。
    void applySimSettings();
    // 文書の中身で今のシーンを置き換える（読み込み・起動時のシーン指定・XML の
    // 適用）。keepSameTerrain = 文書のテレインが今のものと同じなら手元の格子を
    // 保つ（XML の適用だけ。シーンの読込はファイルから読み直す）。
    void loadDocument(const wizengine::editor::SceneDocument& doc, bool keepSameTerrain);
    // 読込のステータスの末尾に足す日本語の唯一の組み立て: 文書の警告の件数
    // （warnCount、0 なら出さない）+ 直前の読込で出た注意（テレイン・共通イベント・
    // 共用 UI。返して消す）+ テレインの合成方式の注意（terrainCombineCaveat(true)）。
    // 1 回の読込で 1 回だけ呼ぶ（2 回呼ぶと合成方式の注意が 2 回出る）。
    std::string loadStatusSuffix(std::size_t warnCount);
    // ジョイントの端点に使う物理ボディ番号。-1 は地面。
    std::size_t jointBodyId(int objectIndex) const;
    void buildContactReleases();  // 触れたら外す（約束 v42）。buildJoints の中から

    // RENDER thread: 実体のできていないオブジェクトのレンダラブルを作り、
    // 削除済みのものを片付ける。applyToRenderer の先頭から呼ぶ。
    void syncRenderables();
    // RENDER thread: ライトも同じ流儀で（生成・破棄・状態反映）。
    void syncLights();

    // ライト・カメラを SceneConfig の初期値へ戻す（clear と、ライト/カメラを
    // 持たない古い保存文書の読み込み）。PHYSICS thread。
    void resetLightsToDefaults();
    void resetCamerasToDefaults();

    // 地面・環境光の差し替え（PHYSICS thread）。物理の床が変わるときは
    // その場で作り直し、見た目は dirty を立てて RENDER スレッドに任せる。
    void setGroundAndEnvironment(const wizengine::editor::GroundDesc& ground,
                                 const wizengine::editor::EnvironmentDesc& env);
    // 描画設定（文書の <visual>）の差し替え（PHYSICS thread）。適用は
    // RENDER スレッド（Filament を触るのはそのスレッドだけ）。
    void setRenderDesc(const wizengine::editor::RenderDesc& render);
    // 地面 / テレインをエディタ選択にする（追加・開いた直後に Inspector へ
    // 出すため）。エディタカメラのオブジェクト選択は外す（排他）。PHYSICS thread。
    void selectSceneItem(EditorState::SelKind kind);
    // 物理の床の姿勢を ground_ の置き場所へ（作り直さない）。PHYSICS thread。
    void placeGroundBody();
    // 床の箱の中心と向き（上面 = 地面の面）。
    void groundBodyPose(chrono::ChVector3d& center, chrono::ChQuaternion<>& rot) const;
    // ground_.half の物理の床を作り直す（初回は新規作成）。地面を削除して
    // あれば当たり判定の無い固定フレーム（ジョイントのワールド側の受けだけ）。
    // PHYSICS thread。
    void rebuildGroundBody();
    // RENDER thread: 見える地面の作り直し（applyToRenderer のロック中）。
    void syncGround();

    // ---- テレイン（SceneTerrain.cpp、すべて PHYSICS thread）----------------
    // publishTerrainField の指定: Undo の記録を残すか消すか。
    enum class TerrainHistory { Keep, Clear };
    // 同じく .terrain との関係（terrainFile_）: そのまま / 書くべき変更がある /
    // ファイルと一致している / ファイルが見つからない / ファイルが読めない
    // （壊れている・形が範囲外など）。Keep は引数専用（terrainFile_ には入らない）。
    // Missing / Unreadable は field = nullptr と一緒に渡す（Missing:
    // 文書上はテレインがあるが格子は無い = 描画も当たり判定もしない・編集できない・
    // 保存でファイルを作らない・XML には名前と背番号を残す）。
    enum class TerrainFileState { Keep, Dirty, Saved, Missing, Unreadable };
    // editTerrainField の記録の仕方: 記録しない（取り消しそのもの）/ この書き換えを
    // Undo に 1 段積む / 筆のストロークの「変更前」に足す（end で 1 段積む）。
    enum class TerrainRecord { None, Undo, Stroke };
    // 格子の書き換えで何が変わったか（ビットの組）: Shape = 高さ・穴（メッシュと
    // 当たり判定）、Paint = 塗り分けの重み（描画のスプラットだけ）。
    // editTerrainField が publishTerrainField へ渡す。
    enum class TerrainChanged : unsigned { Shape = 1, Paint = 2, Both = 3 };
    static bool terrainChangeHas(TerrainChanged changed, TerrainChanged part) {
        return (unsigned(changed) & unsigned(part)) != 0;
    }
    // 以下 3 つは hasTerrain_ と同じく、PHYSICS スレッドか objectsMutex_ を持って呼ぶ。
    // 今のテレインに .terrain へ書いていない変更があるか（保存で書く目印）。
    bool terrainDirty() const { return terrainFile_ == TerrainFileState::Dirty; }
    // 文書上はテレインがあるが、ファイルが無い・読めないので格子が無いか。
    bool terrainMissing() const {
        const TerrainFileState f = terrainFile_;
        return f == TerrainFileState::Missing || f == TerrainFileState::Unreadable;
    }
    // Missing のうち、ファイルはあるが読めない方か（terrainUnreadableFile_ が意味を持つ間）。
    bool terrainUnreadable() const { return terrainFile_ == TerrainFileState::Unreadable; }
    // 格子のあるテレインがあるか（Missing は含まない）。
    bool terrainLoaded() const { return hasTerrain_ && !terrainMissing(); }
    // 高さ格子の差し替え。**格子・描画の dirty・テレインの有無・ファイルとの関係
    // （terrainFile_）・Undo の消去を触るのはここだけ**（保存の成功で Saved に戻す
    // saveTerrainData を除く）。
    // field = null ならテレイン無し（当たり判定も即外し、ファイルとの関係は Saved =
    // 外した物に書く変更は無い）。ただし file が Missing / Unreadable なら「文書上は
    // ある・格子は無い」テレイン（hasTerrain_ は立てたまま、その状態を覚える）。
    // desc はそのまま覚える（丸めない = 呼び手が clampTerrain 済み）。
    // 格子が変わったら描画の dirty を立て、表面だけの変更は表面の dirty だけ。
    // 最後に syncBackend を呼ぶ（テレインは Core を要する。全消しなど有無が
    // 変わらない呼び手もこれで系を選び直す）ので、読込では他の中身を作り終えて
    // から呼ぶこと。省くのは筆の 1 パス（brushPass）のときだけ。系を作り直した場合は、その中
    // （rebuildPhysicsWorld → rebuildTerrainBody）で当たり判定も組まれる。
    // そうでなければ、格子が変わったか当たり判定が無いときにその場で張り直す
    // （ゴーストに格子を渡し直すだけ）ので、戻ったときは必ず今の格子と一致している。
    // ただし筆のストローク中は張り直さない（endTerrainStroke が 1 回張る）。
    // history = Clear は筆のストロークも捨てる（abortTerrainStroke。形の変更・
    // 読込・開くなど = 記録が今の格子に当てられなくなる操作）。
    // changedCells = 書き換えたセルの矩形（TerrainEdit の rect と同じセル単位）。
    // 空なら格子全体の作り直し、空でなければ触ったチャンクだけ描画を作り直す
    // （同じ形の格子の書き換え = editTerrainField だけが渡す）。
    // brushPass = 筆のストロークの 1 パス（editTerrainField が TerrainRecord::Stroke
    // のときだけ true）。テレインの有無が変わらないので syncBackend を省く。
    // layers = 塗り分けの層（.terrain の LAYR。呼び手が sanitizeTerrainLayers 済み）。
    // **terrainLayers_ を書くのはここだけ**: 渡されればそれ（読込・開く・層の変更・
    // 旧属性の取り込み）。null なら、格子が無くなるか別のテレイン（名前か背番号が
    // 変わる）になるときは既定へ戻し、それ以外は今のまま。変われば描画の層の
    // dirty を立てる。
    // changed = changedCells で何を書き換えたか（editTerrainField だけが渡す）:
    // Shape なら描画のチャンクを作り直して当たり判定を張り直し、Paint なら描画の
    // スプラットの矩形だけ送り直す。changedCells が空（格子の丸ごとの差し替え）は
    // どちらも全体。
    // scatter = 散布物（.terrain の TREE。呼び手が sanitizeScatter 済み）。
    // **terrainScatter_ を差し替えるのはここだけ**で、規則は layers と同じ（渡されれば
    // それ、null なら格子が無くなるか別のテレインになるときは既定、それ以外は今の
    // まま）。中身が今と同じなら差し替えない（ポインタを見る側に変化を知らせない）。
    void publishTerrainField(const wizengine::editor::TerrainDesc& desc,
                             std::shared_ptr<const wizengine::terrain::HeightField> field,
                             TerrainHistory history, TerrainFileState file,
                             const wizengine::terrain::GridRect& changedCells = {},
                             bool brushPass = false,
                             const wizengine::terrain::TerrainLayers* layers = nullptr,
                             TerrainChanged changed = TerrainChanged::Both,
                             std::shared_ptr<const wizengine::terrain::TerrainScatter> scatter =
                                 nullptr);
    // publishTerrainField の中（objectsMutex_ の下）: 渡された file と格子の有無
    // （on / missing）から terrainFile_ を決める。
    void settleTerrainFileState(TerrainFileState file, bool on, bool missing);
    // 形の変更（size / pos = 値を保って置き直し、resolution = 再サンプル、
    // height = 比例伸縮）。.terrain が持つ形（size / resolution / height）が
    // 変われば Undo を消してファイルの dirty を立てる。pos だけなら格子を置き
    // 直すだけ（Undo もファイルもそのまま）。形が同じなら表面だけ（テレインが
    // 無ければ値を覚えるだけ）。keepShape なら height の変更は比例伸縮の
    // 代わりに上限だけを変える（格子はそのまま、新しい上限を超える所は切る）。
    // 1 回の操作の指示なので TerrainDesc には持たない。
    // status が空でなければ、publish の前にそれをステータスに出す（再サンプル
    // した・切った点があれば、その知らせを後ろに足す = 部分更新の文を消さない）。
    // 戻り値はその形の変更の知らせ（無ければ空。後で別のステータスを出す
    // 呼び手 = 自動塗りが、その文の後ろに添えるため）。
    std::string reshapeTerrain(const wizengine::editor::TerrainDesc& next,
                               bool keepShape = false,
                               const std::string& status = std::string());
    // 格子の書き換えの唯一の口（コピーオンライト）: 今の格子をコピーして
    // mutate(コピー) を呼び、publishTerrainField で差し替える（Undo は残し、
    // ファイルの dirty を立て、描画は rect に触れたチャンクだけ作り直す）。
    // rect はセル単位（TerrainUndo の約束）で、mutate が書き換える範囲を包むこと。
    // record = Undo なら rect の元の値を Undo に 1 段積み、Stroke なら筆の
    // ストロークの「変更前」に足す（growEdit）。Stroke 以外は、筆のストローク中
    // なら先にそれを終える（記録の順序を崩さない）。mutate が false を返したら
    // 何も出さない（記録も積まない）。テレインが無ければ何もせず false。
    // changed = mutate が書き換えるもの（高さ・穴 = Shape、重み = Paint、両方 =
    // Both）。描画と当たり判定の作り直しをそれに絞る。
    // scatter = 格子と同じ publish で差し替える散布物（取り消しが格子と配置を 1 回で
    // 戻すため。null = 今のまま）。mutate が false なら差し替えない。
    bool editTerrainField(
        const wizengine::terrain::GridRect& rect,
        const std::function<bool(wizengine::terrain::HeightField&)>& mutate,
        TerrainRecord record, TerrainChanged changed,
        std::shared_ptr<const wizengine::terrain::TerrainScatter> scatter = nullptr);
    // 生成した高さ（gen の格子値）を今の格子へ入れる（穴・形は今のまま。Undo は
    // 1 段、ファイルの dirty を立てる）。形が今の格子と食い違えば入れずに false
    // （what = 何の格子か、英語の LOGW に出す。例 "generated"）。
    bool replaceTerrainHeights(wizengine::terrain::HeightField&& gen, const char* what);
    // 今の格子の高さをノイズで作り直す（形・穴はそのまま。Undo は 1 段）。
    void generateTerrainNoise(const wizengine::editor::TerrainNoiseParams& n);
    // 自動塗り（SceneTerrainPaint.cpp）: 今の格子の全セルの塗り分けの重みを、
    // 傾きと高さの帯（edit.terrain の autopaint。送られなかったキーは既定の帯）で
    // 書き直す（高さ・穴はそのまま。Undo は 1 段、ファイルの dirty を立てる）。
    // notes = 結果のステータスの後ろに添える文（同じ 1 通で当てた形の変更の知らせ）。
    void autoPaintTerrain(const nlohmann::json& rules, const std::string& notes = std::string());
    // 最後の編集を 1 段取り消す（結果はステータス）。
    void undoTerrain();

    // ---- テレインの出入り（SceneTerrainFile.cpp、すべて PHYSICS thread）-------
    // 文書の <terrain> から今のテレインを作る（loadDocument から）。
    // keepSameTerrain かつ同じテレイン（sameTerrainIdentity）なら格子を保って
    // pos と表面だけ取る、旧形式ならノイズで一度生成、新形式なら .terrain を
    // 解決して読む。
    void setTerrainFromDocument(const wizengine::editor::SceneDocument& doc,
                                bool keepSameTerrain);
    // 新形式の <terrain>（doc）を解決 → 読む → publish する（setTerrainFromDocument
    // から）。一覧を取り直してから desc.data / guid を assets/terrains/ で解決し、
    // 読めれば読んだ形（data / guid / size / resolution / height）で Saved として
    // 出す。読めなければ Missing = 文書の desc をそのまま（XML の
    // data / guid を保つ）格子無しで出す:
    //   * ファイルが決まらない → Missing
    //   * ファイルはあるが使えない（readTerrainFile が断る）→ Unreadable
    //     （そのファイルは使わず上書きもしない）
    // 理由（英語）は LOGW に、注意は loadCaveat_ に足す。
    void loadTerrainField(const wizengine::editor::TerrainDesc& doc);
    // name のファイルを読み、使えるなら desc.position に置いた格子を返して、desc の
    // data / guid / size / resolution / height を読んだ値で埋める（位置と表面は
    // そのまま）。layers にはファイルの層（sanitizeTerrainLayers 済み）、scatter には
    // ファイルの散布物（sanitizeScatter 済み）を入れる。
    // **使えないファイル**は null と英語の reason（desc・layers・scatter は触らない）:
    //   * 読めない（壊れている・形式が違う）
    //   * 背番号が全部 0（背番号での解決と食い違う）
    //   * 形が clampTerrain を通すと変わる（解像度 2048・size 5000 など。エディタの
    //     範囲で丸めて使うと、保存で共有ファイルが黙って劣化する）
    // 範囲の定義は clampTerrain の 1 か所で、ここは「通すと変わるか」を比べるだけ。
    // loadTerrainField と openTerrain が使う。
    std::shared_ptr<const wizengine::terrain::HeightField> readTerrainFile(
        const std::string& name, wizengine::editor::TerrainDesc& desc,
        wizengine::terrain::TerrainLayers& layers, wizengine::terrain::TerrainScatter& scatter,
        std::string& reason) const;
    // 旧属性 <terrain texture tile>（legacy）を層 0 へ取り込む唯一の口
    // （setTerrainFromDocument の全経路が読込の後に呼ぶ）。読めているテレインで、
    // 旧属性にテクスチャがあり、層 0 のテクスチャが空のときだけ取り込んで
    // ファイルの dirty を立てる（次の保存で .terrain に移り XML から消える）。
    // 層 0 が既にあればファイルが勝つ（LOGI）。Missing は取り込めない（保存で
    // 属性が落ちる。受け入れ済み）。注意の文は loadCaveat_ の後ろに足す。
    void adoptLegacySurface(const wizengine::editor::TerrainLegacyDesc& legacy);
    // 文書のテレインが name を参照しているか（テレインがあり、大文字・小文字を
    // 問わず一致）。Missing（格子が無い）も含む。「参照している名前か」の唯一の判定。
    bool refersToTerrain(const std::string& name) const;
    // name が読めている今のテレインの名前か（terrainLoaded() && refersToTerrain）。
    // 未保存でファイルが無いテレインも含む。Missing は含まない（同じ名前を開き
    // 直せる）。「今のテレインか」の唯一の判定。
    bool isCurrentTerrain(const std::string& name) const;
    // name が、いま参照している読めないファイル（Unreadable の terrainUnreadableFile_）か
    // （大文字・小文字を問わず一致）。改名がその名前の追従に使う。
    bool isUnreadableTerrainFile(const std::string& name) const;
    // a が今のテレインと同じものか（背番号が両方にあれば背番号、無ければ名前）。
    // Missing なら false（XML の適用で読み直す）。
    bool sameTerrainIdentity(const wizengine::editor::TerrainDesc& a) const;
    // desc の名前が空なら base から空いている名前（uniqueName）を、背番号が空なら
    // 新しい背番号を入れる（空でない方はそのまま）。新しいテレインの名前と背番号を
    // 決める唯一の口: 新規・旧形式の読込は両方を空にしてから呼び、保存は欠けて
    // いる方だけを埋める。
    void fillTerrainIdentity(wizengine::editor::TerrainDesc& desc,
                             const std::string& base) const;
    // 名前と背番号を新しく決めて（fillTerrainIdentity）、ファイルの dirty を立てて
    // 出す（Undo は消す）。新しいファイルなので層は全部既定に戻す。
    // 付けた名前を返す。
    std::string publishNewTerrain(wizengine::editor::TerrainDesc desc,
                           std::shared_ptr<const wizengine::terrain::HeightField> field,
                           const std::string& base);
    // 保存（"save" の document() の前）。格子のあるテレインがあり、dirty か
    // ファイルが無いときだけ書く（Missing は格子が無いので書かない）。名前が無ければ
    // sceneName から採る。書いた名前を written に（書かなければ空）。失敗なら
    // false と英語の reason。
    bool saveTerrainData(const std::string& sceneName, std::string& written,
                         std::string& reason);
    // ハイトマップ（16 ビットの高さ画像）の取り込み。file は assets/ からの相対
    // パス（.raw = RAW16、それ以外は画像 = loadImageGray16）。今の全幅・高さ・
    // 解像度に合わせて高さだけを差し替える（replaceTerrainHeights = 穴は保ち、
    // 取り消し 1 段、未保存の印が付く）。flipRows は行（Z）の向きを逆にして読む。
    // 形式の検査は terrain/Heightmap。画像だけは、デコードの前に見出しで正方形と
    // 上限を断る（上限の値は Heightmap の定数）。結果はステータスに出す。格子の
    // あるときだけ。
    void importTerrainHeightmap(const std::string& file, bool flipRows);
    // ハイトマップの書き出し。format = "raw" | "png"。書き先は
    // assets/terrains/<名前>.raw|.png。既にあれば overwrite のときだけ置き換える
    // （でなければ断る）。expected が空でなく今のテレインの名前と違えば断る
    // （ブラウザが確かめた後にテレインが変わった）。穴は書かない。結果は
    // ステータスに（書き先は絶対パス）。
    void exportTerrainHeightmap(const std::string& format, bool overwrite,
                                const std::string& expected);
    // Missing の説明の文（日本語 1 文。Missing でなければ空）。読込の注意と /scene の
    // terrainMissing が同じ文になる唯一の口。Unreadable は terrainUnreadableFile_ の
    // 名前、Missing は文書の名前（無ければ背番号）で呼ぶ。PHYSICS スレッドか
    // objectsMutex_ を持って呼ぶ。
    std::string terrainMissingText() const;
    // /scene のテレイン部分（hasTerrain / terrain（+ layers / scatter）/ terrainDirty /
    // terrainMissing /
    // terrainOpen / terrainFiles / heightmapFiles）。
    // hierarchyJson（objectsMutex_ を持った HTTP スレッド）から呼ぶ。
    nlohmann::json terrainJson() const;
    // assets/terrains/ を走査し直す（警告は LOGW）。
    void refreshTerrainFiles();
    // 今のテレインの名前でハイトマップの書き出し先を調べ直し、heightmapFiles_ に
    // 覚える（PHYSICS スレッド、または物理スレッドを始める前の build()。build() は
    // refreshTerrainFiles 経由）。名前が変わったとき（publishTerrainField・改名・
    // 保存で名前を決めたとき）・書き出したとき・refreshTerrainFiles が呼ぶ。
    void refreshHeightmapFiles();

    // ---- edit.terrain の受け口（SceneTerrainEdit.cpp、すべて PHYSICS thread）--
    // 入口の applyTerrainOp / applyTerrainFileOp は「エディタの実装」の節。
    // 新規（平ら・既定の大きさ・今の位置と表面）。名前は base（空ならシーン名）から。
    void newTerrain(const std::string& base);
    // 塗り分けの層 index（0〜kSplatChannels-1）を patch（{texture?, tile?}、送られた
    // キーだけ）で変える。sanitizeTerrainLayers を通し、変われば publish（ファイルの
    // dirty。Undo の対象にはしない）。型の合わないキーがあれば何も変えない。結果は
    // ステータス。格子のあるテレインだけ（Missing は呼び手が断る）。
    void editTerrainLayer(int index, const nlohmann::json& patch);
    // 散布物の原型 index（0〜kMaxScatterPrototypes-1）を patch（{file?, scale?,
    // trunkRadius?, trunkHeight?, collide?}、送られたキーだけ）で変える
    // （SceneTerrainScatter.cpp）。その原型だけ sanitizeScatterPrototype を通し、
    // 変われば publish（ファイルの dirty。Undo の対象にはしない = 筆のストローク中
    // でも閉じない）。型の合わないキーがあれば何も変えない。結果はステータス。
    // 格子のあるテレインだけ（Missing は呼び手が断る）。
    void editTerrainPrototype(int index, const nlohmann::json& patch);
    // 名前のファイルに差し替える（名前は一覧の綴り）。一覧に無い・使えない
    // （読込と同じ判定）なら何も変えない。
    void openTerrain(const std::string& name);
    // ファイルの名前の変更（背番号は変えない）。今のテレインなら参照も変える。
    // 今のテレインの名前（未保存でファイルが無くても）へ別のテレインを改名する
    // のは「既にある」と同じエラー（次の保存でそのファイルを上書きしてしまう）。
    void renameTerrain(const std::string& from, const std::string& to);
    // ファイルを OS のごみ箱へ移す（TerrainLibrary::remove）。エディタモードだけ。
    // 今のテレイン（未保存でファイルが無くても）は消さない。
    void deleteTerrain(const std::string& name);
    // ファイルを新しい背番号で複製し（TerrainLibrary::duplicate、名前は _2 など）、
    // 複製を開く（openTerrain）。エディタモードだけ（applyTerrainFileOp が断る）。
    // 複製できなければ何も変えない。複製のあと開け
    // なかったときは、複製のファイルは残る（ステータスは開けない理由）。
    void duplicateTerrain(const std::string& name);

    // 高さ格子とテレインの姿勢（terrainPose_）を terrainFieldMutex_ の中で組で
    // 写す（ロックは自分で取る = 末端のロック）。姿勢だけ要る呼び手もこれを使う。
    // scatter を渡せば散布物も同じロックの中で写す。
    std::shared_ptr<const wizengine::terrain::HeightField> copyTerrainFieldAndPose(
        BodyTransform& pose,
        std::shared_ptr<const wizengine::terrain::TerrainScatter>* scatter = nullptr) const;

    // テレインの当たり判定（自前の接触。PhysicsWorld::setTerrain）を今の高さ
    // 格子で張り直す。テレインが無ければ接触を止めるだけ（ゴーストは
    // PhysicsWorld が持ち続ける）。PHYSICS thread（objectsMutex_ を持たずに呼ぶこと）。
    // 例外は投げない: 失敗は中で捕まえて LOGE とステータスに出し、当たり判定の
    // 無いテレイン（terrainPhysId_ が無効、高さ格子と見た目はそのまま）で続ける。
    void rebuildTerrainBody();
    // 上の本体（例外をそのまま投げる）。rebuildTerrainBody からだけ呼ぶ。
    void rebuildTerrainBodyUnguarded();
    // 掘れる地面（約束 v34。SceneTerrainDeform.cpp）。start は張れたら true（false = 動かない地面へ）。
    bool startDeformableTerrain(std::shared_ptr<const wizengine::terrain::HeightField> field);
    void pullDeformableTerrain();     // 物理のパスの後: 変わった高さを描画の格子へ
    void drawLooseParticles(const std::vector<float>& xyzr);  // RENDER: 離れた粒を玉で描く（v55）
    nlohmann::json deformTerrainJson() const;  // /scene の terrainDeform（張っていなければ null）
    // 1 次元のシャフト網（約束 v35。SceneShafts.cpp）。build は buildJoints の最後から呼ぶ。
    void buildShafts();
    void pullShafts();                  // 物理のパスの後: 軸とモータの状態を読み戻す
    nlohmann::json shaftsJson() const;  // /scene の shafts（張っていなければ null）
    // テレインの接触を止めて番号を手放す（番号は先に手放す）。例外は外へ
    // 出さない（LOGE）。
    void releaseTerrainContact();
    // 散布物の幹の当たり判定（SceneTerrainScatterBody.cpp、すべて PHYSICS thread。
    // objectsMutex_ を持たずに呼ぶこと）。幹は 1 個の固定ボディの複合形状で、ボディの
    // 姿勢 = テレインのフレーム、形の位置 = 格子のローカル。
    // 今のボディの番号と幹の控えを手放す（退場はさせない。系の作り直しは古い系ごと
    // 捨てるのでこれだけを呼ぶ）。
    void forgetScatterBody();
    // 今のボディを退場させて番号を手放す（無ければ何もしない）。
    void releaseScatterBody();
    // 今の格子と散布物で組み直す。幹の形が今の有効なボディと同じなら何もしない（kept の
    // ログだけ）。違えば前のボディは退場。当たる幹が無ければボディを作らない。接触の
    // 報告はテレインの番号に寄せる（setAlias）。シミュレート中に幹が増減したら全ボディを
    // 起こす（眠った物が消えた幹の上に浮いたまま残らないように）。
    // 組み立ての例外は投げない: 中で捕まえて LOGE とステータスに出し、幹なしで続ける。
    void rebuildScatterBody();
    // 今の格子と散布物で、セル範囲 cells が当たる幹の足元に掛かるか
    // （terrain::scatterTouches）。格子か散布物が無ければ false。
    bool terrainShapeTouchesTrunks(const wizengine::terrain::GridRect& cells) const;
    // テレインのフレームが変わった: ボディを置き直すだけ（形は作り直さない）。
    void placeScatterBody(const BodyTransform& pose);
    // テレインがあるのに形の記録（proxy）を持たない動くボディ
    // （PhysicsWorld::terrainContactShape が BoundingBox = 安全網の AABB で
    // 粗く当たる物）を LOGW 1 行で名前付きで知らせる。顔ぶれが前回と同じなら
    // 黙る。PHYSICS thread。
    void warnTerrainPassThrough();
    // テレインがあり、NSC で `<option combine>` が min 以外
    // なら、LOGW を 1 回出して日本語の注意書き（ステータスの後ろに足す文）を
    // 返す。それ以外・同じ合成方式で既に知らせた後は空文字列。force = 前回の
    // 記録を捨てて必ず知らせ直す（シーン読込）。PHYSICS thread。
    std::string terrainCombineCaveat(bool force);
    // 筆のストロークを記録せずに捨てる（PHYSICS thread、publishTerrainField が
    // Clear のとき）。張り直し待ちの印も消えるので、呼び手が先に読んでおく。
    // SceneTerrainSculpt.cpp。
    void abortTerrainStroke();
    // 散布の筆（SceneTerrainScatter.cpp、PHYSICS thread）。stampTerrain が先頭で呼ぶ:
    // stamps のうち散布の道具（brushScatters）のものだけを scatterStamp で今の配置の
    // コピーへ当て、変わればストロークの「変更前」に配置を写して（growScatter）
    // 差し替える（筆の 1 パス = 同じ格子なのでメッシュも当たり判定も作り直さない）。
    // ストロークが開いていなければ何もしない。上限に当たったらストロークに 1 回
    // だけステータスで知らせる。
    void stampScatter(const std::vector<wizengine::terrain::BrushStamp>& stamps);
    // 取り消しの記録の配置を今の散布物へ当てた新しい実体を返す（applyScatterEdit。
    // publish はしない = 呼び手の undoTerrain が格子と 1 回の publish にまとめる）。
    // 配置を記録していなければ nullptr。
    std::shared_ptr<const wizengine::terrain::TerrainScatter> undoneScatter(
        const wizengine::terrain::TerrainEdit& edit);
    // 散布物だけを next へ差し替える（格子は field のまま、ファイルの dirty を立てる。
    // 原型の編集・筆・取り消し（格子を戻せなかったとき）の共通の口）。brushPass =
    // 筆の 1 パス（系の選び直しを省く = publishTerrainField の同じ名前の引数）。
    void publishTerrainScatter(const std::shared_ptr<const wizengine::terrain::HeightField>& field,
                               std::shared_ptr<const wizengine::terrain::TerrainScatter> next,
                               bool brushPass);
    // ---- テレインの描画の同期（SceneTerrainRender.cpp、RENDER thread）------
    // テレインの見た目を反映する。applyToRenderer が objectsMutex_ の中で dirty と
    // 値を取り出し、**ロックを外してから**呼ぶ（メッシュ化とアップロード・
    // テクスチャの読込は重い）。
    // rebuildMesh: チャンクを全部作り直す（enabled = false なら外す）。
    // chunks: 作り直すチャンクの矩形（チャンク単位、空 = 無し）。まだ組んで
    // いない（terrainRenderBuilt_ でない）なら全部の作り直しに倒す。
    // splatCells: 塗り分けの重みを送り直すセルの矩形（セル単位、空 = 無し。
    // 全部の作り直しのときは見ずに全体を送る）。
    // updateSurface: 表面（色・材質と層のテクスチャ・タイル）を入れ直す。層の
    // テクスチャはパスが変わった層だけ Renderer が読み直す。
    void syncTerrain(bool rebuildMesh, const wizengine::terrain::GridRect& chunks,
                     const wizengine::terrain::GridRect& splatCells,
                     bool updateSurface, bool enabled,
                     const wizengine::editor::TerrainDesc& desc,
                     const wizengine::terrain::TerrainLayers& layers,
                     const std::shared_ptr<const wizengine::terrain::HeightField>& field);
    // field の chunkRect（チャンク単位）のチャンクをメッシュにして送る（全体 =
    // 全チャンクの矩形）。作れなかった・送れなかったチャンクの数を返す。
    int uploadTerrainChunks(const wizengine::terrain::HeightField& field,
                            const wizengine::terrain::GridRect& chunkRect);
    // field の重みのセルの矩形 cells を Renderer のスプラットへ送る（copySplat →
    // setTerrainSplat）。全体で重みが無ければ 1×1 の既定だけ送る。失敗は false。
    bool uploadTerrainSplat(const wizengine::terrain::HeightField& field,
                            const wizengine::terrain::GridRect& cells);

    PhysicsWorld& physics_;
    wizengine::Renderer& renderer_;
    std::vector<std::unique_ptr<CameraObject>> cameras_;
    std::vector<std::unique_ptr<BoxController>> controllers_;
    std::vector<char> camerasActive_;  // 構造は objectsMutex_ が守る
    std::vector<LightItem> lights_;    // 同上

    std::vector<GameObject> boxes_;
    // compactObjects / compactLights が一覧から外した物の描画の実体（RENDER が片付ける。
    // objectsMutex_ が守る）。{実体の番号, glTF の実体か}。
    std::vector<std::pair<std::size_t, bool>> retiredShapes_;
    std::vector<std::size_t> retiredLights_;
    std::uint64_t objectsEpoch_ = 0;
    // 物理スレッドが計算し、objectsMutex_ 下で結果だけを描画と HTTP に公開。
    struct SolidMonitor {
        int index = -1, joint = -1;
        bool first = true;
        wizengine::physics::SolidCase model{};
        std::array<double,3> force{};
        double limit = 0, period = .1, next = 0;
        int support = 0;
        std::unique_ptr<wizengine::physics::SolidSolver> solver;
        wizengine::physics::SolidResult values;
        nlohmann::json info;
        double scale = 0;
    } solid_;
    void configureSolid(const nlohmann::json& args);
    void updateSolid();
    void resetSolid();
    void syncSolid();
    std::uint64_t solidRevision_ = 0, drawnSolidRevision_ = 0;
    std::size_t solidOverlay_ = GameObject::kInvalidId;
    bool solidVisible_ = false;
    // 実行環境の設定（コンストラクタで受けて以後は読むだけ）。
    SceneSystemConfig sys_;
    bool jointLinesAllowed_ = true;  // setJointLinesAllowed
    std::vector<std::unique_ptr<SceneComponent>> components_;
    GizmoComponent* gizmo_ = nullptr;  // components_ の中の 1 つ（gizmoReadout 用）
    EditorState editor_;
    wizengine::UiState ui_;
    // /scene の "ui" の写しと JSON（版と選択が変わったときだけ組み直す。HTTP スレッド。
    // 中のロックは UiState の末端のロックより前に取る）。
    wizengine::uijson::Cache uiJsonCache_;
    // 地面の物理ボディ。ジョイントの「ワールド側」に使う。
    std::size_t groundPhysId_ = GameObject::kInvalidId;
    // 文書のジョイント番号 → PhysicsWorld のジョイント番号（作れなかった /
    // シミュレートしていないものは kInvalidJoint）。buildJoints が作り、
    // イベントの setMotor と計測（updateJointStats）が引く。物理スレッド専用。
    std::vector<std::size_t> jointPhysIds_;
    std::vector<JointStat> jointStats_;  // poseMutex_ の下
    std::vector<ContactStat> contactStats_;  // poseMutex_ の下
    // このステップの接触（PHYSICS 専用）。updateContactStats(true) が 1 回だけ物理から取り、
    // 直後の runEventGraph の衝突トリガーも同じ一覧を読む（1 ステップに 2 回走査しない）。
    std::vector<ContactInfo> stepContacts_;
    std::vector<ContactStat> contactScratch_;  // updateContactStats の下書き（容量を使い回す）
    // 文書のケーブル番号 → PhysicsWorld のケーブル番号（buildCables が作る）。
    std::vector<std::size_t> cablePhysIds_;
    // ケーブルの節点位置（3 個で 1 節点、ケーブル番号ごと）。snapshot() が
    // 書き、RENDER スレッドが読む。poseMutex_ の下。
    std::vector<std::vector<float>> latestCables_;
    std::vector<double> cableTension_;  // 同上（N）
    std::vector<double> modalHz_;       // 同上
    std::string backendNote_;           // 同上（"core: FEA cable" など）
    // 流体粒子の位置（3 個で 1 粒子。外側は 0 か 1 個 = 補間の lerpPoints を
    // ケーブルと共用するため）。シミュレート中に流体があるときだけ endPhysicsPass が
    // 書く（数万個あるので毎ステップの snapshot では写さない。実体が無くなれば
    // snapshot が空にする = 描画は文書の配置を描く）。poseMutex_ の下。
    std::vector<std::vector<float>> latestFluid_;
    // 流体粒子を作った結果（/scene の fluidStatus）。poseMutex_ の下。
    struct FluidStatus {
        std::size_t particles = 0;   // 作った数（0 = 作っていない）
        std::size_t requested = 0;   // 文書の配置で詰めた数（上限で打ち切る前）
        bool truncated = false;
        std::string error;           // 作れなかった理由（英語）
    };
    FluidStatus fluidStatus_;
    // 流体粒子の実体がいまの系にあって、シミュレート中か（PHYSICS スレッド専用。
    // buildFluid が立て、停止と系の作り直しで下ろす。snapshot が粒子を写すかの判定）。
    bool fluidLive_ = false;
    // 流体粒子を作ったときの EditorState::fluidVersion（Reset が「設計が変わったか」を
    // 見る。PHYSICS スレッド専用）。
    std::uint64_t fluidBuiltVersion_ = ~std::uint64_t(0);
    // RENDER スレッド専用: ケーブルごとの円柱スロット。
    struct CableRender {
        std::vector<std::size_t> renderIds;
        wizengine::editor::Color3 color;
        bool colorSet = false;
    };
    std::vector<CableRender> cableRender_;
    // メッシュアセットのカタログ（文書の <asset>）。構造は objectsMutex_。
    std::vector<MeshAsset> meshes_;
    // 地面と環境光（文書の <ground> / <environment>）。書くのは物理スレッド
    // （loadDocument / clear）、読むのは RENDER スレッド（dirty を見て反映）。
    // どちらも objectsMutex_ の下。物理の床の作り直しは物理スレッドが即座に
    // 行い（rebuildGroundBody）、見た目は RENDER スレッドがフレーム境界で
    // 追いつく（syncGround / 環境光は applyToRenderer 末尾のロック外）。
    wizengine::editor::GroundDesc ground_;
    wizengine::editor::EnvironmentDesc environment_;
    // 描画設定（文書の <visual>）。地面・環境光と同じ扱い: 書くのは物理
    // スレッド、適用は RENDER スレッド（applyToRenderer 末尾のロック外）。
    wizengine::editor::RenderDesc render_;
    bool groundDirty_ = true;  // 初回の applyToRenderer が見た目を作る
    bool envDirty_ = true;
    bool renderDirty_ = true;
    // テレイン（文書の <terrain>）。地面と同じ扱い: 書くのは物理スレッド
    // （publishTerrainField）、desc・有無・dirty は objectsMutex_ の下。描画は RENDER
    // スレッドが applyToRenderer で dirty を拾い、重い作業（全チャンクの
    // メッシュ化とアップロード・テクスチャの読込）は**ロックを外してから**
    // 行う（環境光と同じ）。
    wizengine::editor::TerrainDesc terrain_;
    bool hasTerrain_ = false;
    bool terrainMeshDirty_ = false;     // 形が変わった = チャンクを作り直す
    bool terrainSurfaceDirty_ = false;  // 表面（色・材質）だけ
    // 塗り分けの層（.terrain の LAYR）。terrain_ と同じく objectsMutex_ の下で、
    // 代入は publishTerrainField の中だけ（物理スレッドは読むのにロック不要）。
    wizengine::terrain::TerrainLayers terrainLayers_;
    bool terrainLayersDirty_ = false;   // 層が変わった = 描画の層を入れ直す
    // 格子の一部だけ書き換えた = このチャンクの矩形（チャンク単位）だけ作り
    // 直す。溜まった分は united で広げる。空 = 無し。
    wizengine::terrain::GridRect terrainChunkDirty_;
    // 塗り分けの重みだけ書き換えた = このセルの矩形（セル単位）のスプラットだけ
    // 送り直す。溜まった分は united で広げる。空 = 無し。
    wizengine::terrain::GridRect terrainSplatDirty_;
    // RENDER スレッド専用: Renderer にテレインを組んである（addTerrain 済み）か。
    bool terrainRenderBuilt_ = false;
    // 筆のストローク（PHYSICS スレッド専用）。
    struct TerrainStroke {
        bool active = false;
        wizengine::terrain::TerrainEdit before;  // ストローク前の値（growEdit で育てる）
        wizengine::terrain::GridRect cells;      // 書き換えたセルの和（セル単位）
        // ストローク中に publishTerrainField が飛ばした当たり判定の張り直しが
        // ある（end か、Clear で捨てたときの publish が張る）。
        bool collisionStale = false;
        // 同じく散布物の幹の組み直しを飛ばした（end か、Clear の publish が組む）。
        bool scatterBodyStale = false;
        int passes = 0;       // 格子を実際に書き換えたパスの数
        int stamps = 0;       // そのパスのスタンプの総数
        double passMs = 0.0;  // そのパスの所要時間の合計
        // 散布の筆（stampScatter）: 上限（kMaxScatterInstances）の知らせを出したか
        // （ストロークに 1 回）。配置を書き換えたかは before.hasScatter が持つ。
        bool scatterCapped = false;
        // 🌲（BrushTool::Scatter）のスタンプを当てた（⌫ は数えない）。end で 1 本も
        // 置けていなければ知らせる。
        bool scatterTried = false;
        // 散布のスタンプの計測（endTerrainStroke のログ）: 当てたスタンプの数・
        // 足した / 消した配置の数・scatterStamp の時間の合計と 1 スタンプの最大。
        int scatterStamps = 0;
        std::size_t scatterAdded = 0;
        std::size_t scatterRemoved = 0;
        double scatterMs = 0.0;
        double scatterMaxMs = 0.0;
    };
    TerrainStroke terrainStroke_;
    // 高さ格子の実体。作り直すたびに新しい物へ差し替える（中身は書き換え
    // ない）ので、取り出した shared_ptr は他スレッドで読み続けてよい。
    // ポインタの差し替えと取り出しだけを terrainFieldMutex_（末端のロック:
    // これを持ったまま他のロックを取らない）が守る - 車輪のレイが物理
    // スレッドから毎ステップ引くので、objectsMutex_ とは分けてある。
    std::shared_ptr<const wizengine::terrain::HeightField> terrainField_;
    // 散布物（.terrain の TREE）。格子と同じく作り直すたびに新しい物へ差し替え、
    // 同じ terrainFieldMutex_ の下。書くのは publishTerrainField だけで、読むのは
    // どのスレッドも terrainScatter() を通す（物理スレッドも直接読まない）。
    std::shared_ptr<const wizengine::terrain::TerrainScatter> terrainScatter_ =
        defaultTerrainScatter();
    // 既定の散布物（原型は全部既定・配置なし）の唯一の実体（SceneTerrain.cpp）。
    // 初期値と publishTerrainField の「既定へ戻す」が同じポインタを使う。
    static std::shared_ptr<const wizengine::terrain::TerrainScatter> defaultTerrainScatter();
    // テレインのフレーム（terrain_ の pos + euler。格子は原点基準）。格子と
    // 組で読むので同じ terrainFieldMutex_ の下。書くのは publishTerrainField。
    BodyTransform terrainPose_{0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0};
    // フレームが変わった = 描画のチャンクの変換を当て直す（objectsMutex_ の下。
    // 安いのでロックの中で当てる）。地面の置き場所も同じ扱い。
    bool terrainPoseDirty_ = true;
    bool groundPoseDirty_ = true;
    mutable std::mutex terrainFieldMutex_;
    // テレインの接触の相手（ゴースト）の番号。無い・張れなかったら kInvalidId。
    // ゴーストは PhysicsWorld の持ち物で、張り直しでも同じ番号が返る。
    // 物理スレッド専用。
    std::size_t terrainPhysId_ = PhysicsWorld::kInvalidId;
    // 散布物の幹の当たり判定のボディの番号。当たる幹が無ければ kInvalidId。
    // 物理スレッド専用。
    std::size_t scatterPhysId_ = PhysicsWorld::kInvalidId;
    // 今のボディの幹（形が同じなら作り直さないための控え）。ボディが無ければ空。
    // 物理スレッド専用。
    std::vector<wizengine::terrain::ScatterTrunk> scatterTrunks_;
    // テレインの 2 つの警告の「前回知らせた内容」（繰り返さないため）。物理スレッド専用。
    std::string terrainPassThroughWarned_;
    std::string terrainCombineWarned_;
    // 系が自前の接触を扱えず張れなかった（警告済み）。この間 publish は張り直さない。
    // 張れたとき・releaseTerrainContact（外す・例外）で戻す。
    bool terrainBackendWarned_ = false;
    // 掘れる地面（v34）。deformBase_ = 張ったときの格子、deformLiveField_ = 読み戻して差し替えた格子
    // （作り直しで base へ戻すための目印）。deformHeights_ / deformStats_ / deformTime_ は
    // terrainFieldMutex_ の中で読み書きする（/scene が読む）。
    struct DeformToolStat {
        std::string body;
        DiggingToolStats stats;
    };
    bool deformLive_ = false;
    bool terrainDeformWarned_ = false;
    std::shared_ptr<const wizengine::terrain::HeightField> deformBase_;
    std::shared_ptr<const wizengine::terrain::HeightField> deformLiveField_;
    std::vector<std::pair<std::string, std::size_t>> deformTools_;
    std::vector<double> deformHeights_;
    std::vector<DeformToolStat> deformStats_;
    double deformTime_ = 0.0;
    // 地面から離れた粒（v55。4 個で 1 粒 = x, y, z, 半径）。deformParticles_ / Dirty_ は
    // objectsMutex_、Total_ は terrainFieldMutex_ の中で読み書きし（/scene が読む）、描画の
    // スロットと頂点は RENDER スレッドだけが触る。
    std::vector<float> deformParticles_;
    bool deformParticlesDirty_ = false;
    std::size_t deformParticleTotal_ = 0;
    std::size_t deformParticleShape_ = static_cast<std::size_t>(-1);
    std::size_t deformParticleShapeCount_ = 0;
    std::vector<float> deformParticlePos_, deformParticleNrm_;
    // シャフト網（v35）。shaftMutex_ の中で読み書きする（/scene が読む）。shaftWarned_ は物理スレッドだけ。
    mutable std::mutex shaftMutex_;
    bool shaftLive_ = false;
    bool shaftWarned_ = false;
    std::vector<std::string> shaftNames_;        // 張った軸の名前（網の並び）
    std::vector<std::string> shaftMotorShafts_;  // 電気モータが回す軸の名前（モータの並び）
    std::vector<std::string> shaftNodeNames_, shaftPipeNames_, shaftPumpNames_;  // 油圧（v48）の並び
    std::vector<std::string> shaftCylinderNames_, shaftReliefNames_;  // 油圧（v49）の並び
    std::vector<std::string> shaftPartNames_[3];  // 歯車・クラッチ・燃焼エンジンの name（v52、網の並び）
    wizengine::physics::ShaftNetworkState shaftState_;
    // 直前の読込の注意（loadStatusSuffix が返して消す）。物理スレッド専用。
    // テレインだけでなく、グローバルの計算式 / プレハブ・共通イベント・共用 UI の
    // 読めないファイルの注意も入る箱。
    // 空にするのは loadDocument の先頭だけで、書く側は足す（+=）だけ。
    std::string loadCaveat_;
    // 今のテレインと .terrain の関係（Keep 以外。terrainDirty() / terrainMissing()
    // で読む）。書くのは物理スレッドの publishTerrainField（と保存の成功で Saved に
    // 戻す saveTerrainData）だけ、/scene（HTTP）も読むので atomic。
    std::atomic<TerrainFileState> terrainFile_{TerrainFileState::Saved};
    // Unreadable のとき、実際に読めなかったファイルの名前（背番号で文書と違う名前に
    // 解決したときも、その名前）。terrain_ は文書の値のまま保つので別に持つ。
    // 書くのは物理スレッドの 2 か所（どちらも objectsMutex_ の下）: loadTerrainField
    // （読めなかったとき）と renameTerrain（そのファイルの名前が変わったとき）。
    // 意味があるのは Unreadable の間だけ（terrainMissingText が読む）。
    std::string terrainUnreadableFile_;
    // 今のテレインのハイトマップの書き出し先（.raw / .png）にファイルがあるか
    // （/scene の heightmapFiles。ポーリングのたびにディスクを見ない）。書くのは
    // refreshHeightmapFiles だけ（objectsMutex_ の下）で、呼ぶのは物理スレッドと、
    // 物理スレッドを始める前の build()（refreshTerrainFiles 経由）。読むのは terrainJson。
    struct HeightmapFilesFound {
        bool raw = false;
        bool png = false;
    };
    HeightmapFilesFound heightmapFiles_;
    // assets/terrains/ の窓口（一覧・解決・改名・採番）と編集の取り消しの記録。
    // どちらも Scene が持つ（コンストラクタで作る）。
    std::unique_ptr<wizengine::terrain::TerrainLibrary> terrainLibrary_;
    std::unique_ptr<wizengine::terrain::TerrainUndoStack> terrainUndo_;
    std::mutex objectsMutex_;  // boxes_ の構造を変えるときだけ取る
    // グローバルの計算式・プレハブ・共用 UI の「読んだ / 書いたときの中身」（種類と名前 →
    // 正規化した XML。scene/LibraryFlow）。保存で比べて変わったものだけ書く。全消し・読込で
    // 空にする。PHYSICS。
    wizengine::LibraryBaseline libBaseline_;
    // ---- イベントでのシーンの切り替え（PHYSICS スレッド専用）---------------------
    // 頼まれた切り替え先（runGraphAction が書き、stepPhysics の終わりに startSceneSwitch が
    // 取り出す）。has = 頼まれている（名前が空 = 今のシーンを読み直す）。
    bool sceneSwitchPending_ = false;
    std::string sceneSwitchName_;
    SceneFadeSpec sceneSwitchFade_;
    // フェード付きの切り替えの進み具合（SceneSwitch.cpp の冒頭の時間割）。
    //   Out: 暗くなっている（start = 暗さ 0 の時刻。明けている途中から始めたら、その暗さの
    //        ぶん前へずらす）。暗くなりきって暗転の間を置き、描画の 2 フレームも暗くなり
    //        きったら、読み込み済みの doc へ切り替えて In へ。
    //   In:  明けている（start = 明け始める時刻 = 切り替えた時刻 + 暗転の間）。明けきったら None。
    struct SceneTransition {
        enum class Phase { None, Out, In };
        Phase phase = Phase::None;
        double start = 0.0;
        double seconds = 0.5;  // 片道の秒数
        float r = 0.0f, g = 0.0f, b = 0.0f;
        // Out の間の切り替え先（暗くし始める前に読んで確かめた文書）。
        std::string name;
        std::unique_ptr<wizengine::editor::SceneDocument> doc;
        std::size_t warnCount = 0;
    };
    SceneTransition sceneFade_;
    // 最初に切り替える直前のシーン（戻り先）。シミュレートの開始・止めた後・利用者が
    // 読込 / 全消し / XML の適用をしたら捨てる。document() の写し（番号を詰めた文書。
    // 共通イベント・グローバルの計算式 / プレハブ / 共用 UI は中身ごと入っている）と、
    // 保存の目印（libBaseline_・変更のある共通イベントの名前）= 戻ったときに未保存の
    // 編集を失わない（ファイルからは読み直さない）。
    struct SwitchReturn {
        wizengine::editor::SceneDocument doc;
        std::string sceneFile;
        wizengine::LibraryBaseline baseline;
        std::vector<std::string> dirtyEvents;
    };
    std::unique_ptr<SwitchReturn> switchReturn_;
    // loadDocument の切り替え: switching = 切り替え / 戻しの中（戻り先を捨てない）、
    // keepLibraries = 文書に入っている共通 / グローバルの中身をそのまま使う（ファイルを
    // 読まない・libBaseline_ を空にしない。戻すときだけ）。
    bool sceneSwitching_ = false;
    bool loadKeepsLibraries_ = false;
    // OpenXR モード: ensureHmdCamera を呼んだ（= シーンを切り替えたら選び直す）と、その番号。
    bool hmdMode_ = false;
    std::atomic<std::size_t> hmdCamera_{0};
    std::atomic<std::uint64_t> hmdRecenter_{0};
    std::mutex poseMutex_;
    std::vector<BodyTransform> latestPoses_;  // one per box, in box order
    // 休ませた物（約束 v22、シミュレート中だけ）= 描かない。latestPoses_ と同じ並び（1 = 隠す）。
    std::vector<std::uint8_t> latestHidden_;
    // 実行中にキネマティックにした物（制御器の body:<名前>.kinematic など、約束 v56）。
    // latestPoses_ と同じ並び（1 = 今キネマティック）。/scene の objects の kinematicNow に出す。
    std::vector<std::uint8_t> latestKinematic_;
    // 階層一覧に出す今の重さ (kg) と速さ (m/s)。latestPoses_ と同じ並び。
    struct BodyStat {
        double mass = 0.0;
        double speed = 0.0;
    };
    std::vector<BodyStat> latestStats_;
    // latestPoses_ がどの時刻のものか（シミュレーション時刻 s）。snapshot() が
    // 姿勢と一緒に書く。外から測るとき、姿勢と時刻を別々に読むと 1 往復ぶん
    // ずれる（落下中は数 cm になる）ので、/scene の JSON に添えて返す。
    double latestPoseTime_ = 0.0;  // poseMutex_
    // 置き直し（reset）のときの simClock_。poseTime をそこからの秒数にするため
    // （/stats の simTime と同じ数え方。PHYSICS スレッドだけが触る）。
    double poseTimeBase_ = 0.0;
    // ソフトボディの粒子位置（3 個で 1 粒子、オブジェクト番号ごと。剛体は
    // 空）。latestPoses_ と同じく snapshot() が書き、RENDER スレッドが
    // 表面メッシュを組むのに読む。poseMutex_ の下。
    std::vector<std::vector<float>> latestSoft_;
    // snapshot() の下書き（物理スレッド専用。ロックの外で組み、poseMutex_ の下で
    // latest* と swap する = 手元に残るのは 1 つ前の公開ぶんで、次の回に全部書き直す）。
    std::vector<BodyTransform> snapPoses_;
    std::vector<std::uint8_t> snapHidden_;
    std::vector<BodyStat> snapStats_;
    std::vector<std::vector<float>> snapSoft_;
    std::vector<std::vector<float>> snapCables_;
    std::vector<double> snapTension_;
    // RENDER スレッド専用の作業領域（毎フレームの再確保を避ける）。
    std::vector<float> softVerts_, softNormals_;
    // 描画が読むジョイント / ケーブルの設計値の写し（applyToRenderer の線・syncCables）。
    // 一覧の版が変わったフレームだけ写し直す（EditorState::jointsIfChanged）。RENDER 専用。
    std::vector<wizengine::editor::JointDesc> renderJoints_;
    std::vector<wizengine::editor::CableDesc> renderCableDescs_;
    std::uint64_t renderJointsVersion_ = 0;
    std::uint64_t renderCablesVersion_ = 0;
    // 画面のフェード（シーンの切り替えの暗転）。色はリニア、level = 濃さ 0..1。物理が
    // snapshot のたびにそのステップの暗さを latestFade_ へ書き（poseMutex_ の下）、姿勢と
    // 同じフレームに載せて描画が同じ α で補間する = 暗さが描いた姿勢と揃い、切り替えの
    // 瞬間（つながっていない更新）は最新の値 = 塗りつぶしのまま。
    struct ScreenFade {
        float r = 0.0f, g = 0.0f, b = 0.0f;
        float level = 0.0f;
    };
    ScreenFade latestFade_;  // poseMutex_

    // ---- 描画の補間（物理 30 Hz と描画 60 fps の間を埋める）----------------
    // 物理は描画とは別の時計の固定ステップなので、最新の姿勢をそのまま描くと
    // 1 フレームに 0 / 1 / 2 ステップ進むフレームが不規則に混ざり、動く物
    // （とそれを追うカメラ）がガタつく。物理パスの終わりの姿勢を 2 つ持ち、
    // 描画はその間を「1 パスぶん遅れて」補間する。
    struct PoseFrame {
        std::vector<BodyTransform> poses;
        std::vector<std::vector<float>> soft;    // latestSoft_ と同じ並び
        std::vector<std::vector<float>> cables;  // latestCables_ と同じ並び
        std::vector<std::vector<float>> fluid;   // latestFluid_ と同じ並び
        ScreenFade fade;                         // latestFade_ と同じ
        double simTime = 0.0;   // このフレームのシミュレーション時刻 (s)
        double wallTime = 0.0;  // 公開した実時間（steady_clock の秒）
        double timeScale = 1.0; // 公開したときの時間の速さ（補間の進み方）
        std::uint64_t cut = 0;  // 作ったときの poseCut_
        bool valid = false;
    };
    PoseFrame framePrev_, frameCur_;  // poseMutex_
    // snapshot(cut = true) のたびに進む。2 つのフレームの番号が違えば、間で
    // 置き直しなどがあった = 補間しない。poseMutex_ の下。
    std::uint64_t poseCut_ = 0;
    double simClock_ = 0.0;  // PHYSICS: stepPhysics が進めるシミュレーション時刻
    std::atomic<double> timeScale_{1.0};  // setTimeScale（どのスレッドからも読む）
    // RENDER スレッド専用: このフレームに描く姿勢（buildRenderFrame が作る）。
    std::vector<BodyTransform> renderPoses_;
    std::vector<std::uint8_t> renderHidden_;  // latestHidden_ の写し
    std::vector<std::vector<float>> renderSoft_;
    std::vector<std::vector<float>> renderCables_;
    std::vector<std::vector<float>> renderFluid_;
    ScreenFade renderFade_;  // このフレームに描く暗さ（音も同じ値で絞る = buildAudioFrame）
    double renderAlpha_ = -1.0;
    double renderSimTime_ = 0.0;

    // ---- カメラのアクション（CameraLookAt / Behind / Orbit）---------------
    // イベントの「そのステップのカメラへの注文」。物理スレッドがノードの発火で
    // 書き（graphRt_.rigs → 毎ステップ cameraRigs_ へ）、RENDER スレッドが
    // applyToRenderer の中で、描画に使うのと同じ補間した姿勢からカメラを
    // 動かす（物理スレッドで動かすと、描画が別の物理ステップの物の姿勢と
    // 組み合わせて、追わせた物が画面で震える）。項目ごとに注文の時刻を持ち、
    // kCameraHoldSeconds 来なければその項目は手放す。
    struct CameraRig {
        double lookStamp = -1.0, behindStamp = -1.0, orbitStamp = -1.0;  // 実時間 s
        int lookObject = -1;
        double lookHeight = 0.0;
        int behindObject = -1;
        double behindSmooth = 0.0, behindAngleDeg = 0.0;
        double distance = 0.0, elevationDeg = 0.0;  // 0 = マウス操作のまま
    };
    std::vector<CameraRig> cameraRigs_;   // poseMutex_
    // 実行状態を捨てるたびに進む（poseMutex_）。RENDER はこれが変わったら
    // カメラを掛かる前の視点へ戻す（Reset・停止・読込）。
    std::uint64_t rigGeneration_ = 0;

    // オーディオの実行中の指示（audioPlay / audioStop / setAudioOverride）。番号は文書の
    // 音源の番号。世代（runGeneration）が変わったら全部 0 / 上書き無しに戻す
    // （ミキサーは世代が変わったら回数を 0 から数え直す = 開始直後の onStart → playAudio
    // も取りこぼさない）。audioMutex_ は末端（中で他のロックを取らない）。
    struct AudioRuntime {
        std::uint64_t play = 0;   // Play の回数
        std::uint64_t stop = 0;   // Stop の回数
        // 最近の Play の時刻（シミュレーション時刻、古い順、最後 = play 回目）。最大
        // kAudioPlayTimes 個。時刻の無い Play は NaN。ミキサーが音の頭を割り付ける。
        std::vector<double> playTimes;
        double volume = std::numeric_limits<double>::quiet_NaN();  // 制御器の上書き
        double pitch = std::numeric_limits<double>::quiet_NaN();
    };
    static constexpr std::size_t kAudioPlayTimes = 16;
    // Play を 1 回数える（時刻も覚える。audioMutex_ を持って呼ぶ）。
    static void audioCountPlayLocked(AudioRuntime& r, double simTime);
    std::mutex audioMutex_;
    std::vector<AudioRuntime> audioRt_;
    std::uint64_t audioRtGeneration_ = ~std::uint64_t(0);
    // 呼び手が先に取った世代で audioRt_ を合わせる（audioMutex_ を持って呼ぶ）。
    void audioSyncLocked(std::uint64_t generation, std::size_t count);
    // buildAudioFrame の下書き（RENDER 専用）。音源の設計値は audioVersion が変わったとき
    // だけ写し直し、他は入れ物の容量を使い回す（カメラごと・フレームごとに確保しない）。
    std::vector<wizengine::editor::AudioSourceDesc> audioFrameSources_;
    std::uint64_t audioFrameSourcesVersion_ = ~std::uint64_t(0);
    std::vector<char> audioFrameAlive_;
    std::vector<AudioRuntime> audioFrameRt_;
    // assets/ の音のファイルの一覧（数秒ごとに取り直す。/scene のポーリングのたびに
    // ディスクを歩かない）。audioClipsMutex_ の下。
    std::mutex audioClipsMutex_;
    std::vector<std::string> audioClips_;
    double audioClipsAt_ = -1.0e9;

    // 制御器（スクリプト）が書いた空気の値（airNow / setAirOverride）。書いたときの世代と
    // 組で持ち、世代が変わったら使わない。airMutex_ の下（HTTP の /scene も読む）。
    std::mutex airMutex_;
    // postCommand / postMessage の受け渡し（INPUT / PHYSICS が取り出す）。
    std::mutex postMutex_;
    std::vector<std::pair<std::size_t, nlohmann::json>> postedCommands_;
    struct PostedMessage {
        std::string name;
        std::uint64_t modeEpoch = 0;   // 送ったときの EditorState::modeEpoch
    };
    std::vector<PostedMessage> postedMessages_;
    // キーボードとゲームパッド（SceneInput.cpp）。stepInput_ だけ PHYSICS 専用、ほかは postMutex_ の下。
    struct PadSource {
        wizengine::pad::State now;  // 無視するボタンを除いた値
        std::uint32_t raw = 0;      // 実際に押しているボタン
        std::uint32_t ignored = 0;  // 離すまで押したことにしないボタン（Reset・途絶の前から押している）
        std::chrono::steady_clock::time_point until{};
    };
    std::vector<KeyEdge> postedKeys_;
    std::map<std::pair<std::size_t, std::string>, std::chrono::steady_clock::time_point> heldKeys_;
    std::vector<PadEdge> postedPads_;
    std::map<std::pair<std::size_t, int>, PadSource> pads_;  // （カメラ, 番号）
    std::array<PadSlot, wizengine::pad::kSlots> padSlots_;
    std::uint64_t inputEpoch_ = 0;  // 上の入力のモードの世代
    StepInput stepInput_;
    double inputReadAt_ = 0.0;  // StepInput::wallDt のための時刻（PHYSICS）
    void rollInputEpoch();
    void clearInput();
    void resetInput();
    void releasePad(PadSource& p);
    void updatePad(int index, std::size_t camera);
    void collectStepInput();
    void expireInput();                 // 途絶えた入力を離す（postMutex_ の下）
    void readHeldInput(StepInput& in);  // 押しているキー・パッドの今の値（postMutex_ の下）
    std::atomic<bool> resetRequested_{false};  // requestReset
    std::atomic<bool> quitRequested_{false};   // requestQuit
    std::atomic<bool> audioMuted_{false};      // setAudioMuted
    std::string tableDialogRequest_;           // requestTableDialog（空 = 無し。postMutex_ の下）

    wizengine::fluid::AirOverride airOverride_;
    std::uint64_t airOverrideGeneration_ = ~std::uint64_t(0);
    // 物理へ最後に渡した重力場（種類・cx cy cz strength）。PHYSICS スレッドだけ。
    int gravityKindApplied_ = 0;
    double gravityApplied_[4] = {0.0, 0.0, 0.0, 0.0};
    bool gravityOverrideWarned_ = false;  // 一様な重力のシーンで書かれた（1 度だけ警告）

    // ---- 触れたトリガー（OnTouch。SceneTouch.cpp）--------------------------------
    // INPUT（カーソル・指）/ RENDER（手）→ PHYSICS: 指している所の標本を、起きた順に渡す。
    struct TouchSample {
        bool down = false;       // 押している / 触れられる手（掴んでいない・見失っていない）
        bool touch = false;      // 指（カーソルだけ）
        std::size_t object = BoxController::kNone;  // 押して選んだ物（カーソルだけ）
        double x = 0.0, y = 0.0;                    // カーソル（ndc）
        double hand[3] = {0.0, 0.0, 0.0};           // 握りの中心（ワールド。手だけ）
        std::size_t camera = 0;                     // 手を見ているカメラ（手だけ）
        double time = 0.0;                          // 積んだ時刻と世代（古い物は捨てる）
        std::uint64_t generation = 0;
    };
    struct TouchQueue {
        std::deque<TouchSample> samples;
        bool dropped = false;  // 溢れて捨てた
    };
    std::atomic<bool> touchWanted_{false};  // OnTouch を使う間だけ積む
    std::mutex touchMutex_;                 // 末端のロック
    std::vector<TouchQueue> touchQueue_;    // カメラごとのカーソル、その後ろに両手（長さは固定）
    void pushTouchSample(std::size_t pointer, TouchSample s);
    void collectTouches();  // PHYSICS: このステップに起きたことを graphRt_.touchEvents へ
    bool advanceTouch(std::size_t pointer, const TouchSample& s);
    void clearTouches();
    const std::vector<wizengine::editor::PrefabDesc>& graphPrefabs();

    // ---- イベントグラフの実行状態（PHYSICS スレッド専用）------------------
    // グラフ本体は EditorState が持ち、ここにあるのは実行のためのキャッシュと
    // 走らせている最中にだけ意味を持つ値。resetGraphRuntime が全部捨てる。
    struct GraphRuntime {
        // 取り込んだグラフの版。EditorState::graphVersion と食い違ったら
        // 一覧をコピーし直す（毎ステップのロックを避けるための番号）。
        std::uint64_t version = ~std::uint64_t(0);
        std::vector<wizengine::editor::EventAssetDesc> assets;
        // 実行の単位 =「付いているアセット 1 個」。同じアセットを複数の
        // オブジェクトに付ければ、その数だけ実体ができる。
        struct InstanceState;
        struct Instance {
            std::size_t asset = 0;  // assets の位置
            int owner = -1;         // オブジェクト番号（-1 = ワールド）
            // 実行状態（下の state の要素）を引いた先。最初に走らせたときに覚える
            // （毎ステップ文字列のキーで引き直さない）。instances を作り直すと消える。
            // state を空にするときは instances も必ず空にする（resetGraphRuntime）。
            InstanceState* state = nullptr;
        };
        std::vector<Instance> instances;
        // 付いているアセットが OnCollision / OnGrab を使っているか（rebuildGraphInstances が
        // 一覧を作り直したときに数える。接触の走査と掴みの計算はこれが立つときだけ）。
        bool wantContacts = false;
        bool wantGrabs = false;
        // OnTouch を使っているか・どの物でも見るか・見る物の番号（同じく rebuildGraphInstances）。
        bool wantTouches = false;
        bool touchAny = false;
        std::set<int> touchTargets;
        // 実体ごとの実行状態。キーは（アセット名, owner）で、一覧を作り
        // 直しても残る - 編集のたびにタイマーが振り出しに戻らないように、
        // 位置ではなく名前で引く（ノードを id で引くのと同じ理由）。
        struct InstanceState {
            // OnTimer の経過秒（ノード id で引く）。
            std::map<int, double> timers;
            // OnCollision が鳴らし済みの接触（ノード id → 接触の通し番号）。1 回の
            // 接触（触れてから離れるまで）で 1 回だけ発火させるため。離れた接触は消す。
            std::map<int, std::set<std::uint64_t>> firedContacts;
            // OnNear で、見ている人が近くにいる物（ノード id とオブジェクト番号）。
            std::set<std::pair<int, int>> near;
        };
        std::map<std::pair<std::string, int>, InstanceState> state;
        bool startFired = false;  // OnSimStart は最初のステップで 1 回だけ
        // 続いている接触（オブジェクト番号のペア、-1 = 地面）→ 触れてからの秒数と
        // 接触の通し番号。触れてから kCollisionEnterSeconds の間は「ぶつかった
        // 瞬間」として OnCollision の候補にする（SceneEvents.cpp の注記）。離れたら消え、
        // また触れれば新しい通し番号 = 新しい衝突。
        struct ContactEpisode {
            double age = 0.0;
            std::uint64_t id = 0;
        };
        std::map<std::pair<int, int>, ContactEpisode> contacts;
        std::uint64_t contactSerial = 0;
        // 最初の収集パスは「覚えるだけ」（false の間）。開始時点で既に触れて
        // いた接触（置いた箱と地面など）を衝突として発火させないため。
        bool contactsPrimed = false;
        // SetFixed アクションが触ったオブジェクト番号。停止時にこれだけ
        // desc.fixed へ戻す（全ボディを毎回触らないための記録）。
        std::set<std::size_t> fixedTouched;
        // 直前のステップで破断したジョイント（文書の番号）。OnJointBreak が
        // 見て、そのパスの終わりで空にする。
        std::vector<int> brokenJoints;
        // カメラのアクションの注文（カメラ番号ごと、PHYSICS 専用）。毎ステップ
        // の終わりに cameraRigs_ へ写す。
        std::vector<CameraRig> rigs;
        // SetVar（while）の変数 → 次に書く合計。一度使った名前は走行の終わりまで持つ（0 に戻すため）。
        std::map<std::string, double> whileVars;
        // このステップに届いたメッセージの名前（collectMessages が毎ステップ入れ替える）。
        std::vector<std::string> messages;
        // PlayAnim で切り替えている最中のオブジェクト（番号で引く）。
        struct MotionPlay {
            std::string clip;     // 実際のつづり
            std::string mode;     // once / loop / hold
            double end = 0.0;     // 終わる時刻（loop では使わない）
            double fade = 0.0;    // 設計のモーションへ戻るときのつなぎ
            bool done = false;    // 最後まで流れた（once はこのステップで片付く）
        };
        std::map<int, MotionPlay> motions;
        // このステップで終わったクリップ（オブジェクト番号とつづり）。OnAnimEnd が見る。
        std::vector<std::pair<int, std::string>> motionEnds;
        // 「そのクリップが無い」と警告済みの組（プレハブ名 + クリップ名）。
        std::set<std::pair<std::string, std::string>> motionWarned;
        // OnTouch の状態（SceneTouch.cpp）。指すもの = カメラごとのカーソル、その後ろに両手。
        struct TouchState {
            scenemath::Vec3 anchor;  // 最後に長さへ足したときの点（物のローカル）
            double length = 0.0;     // 触れてから動かした長さ (m)
        };
        struct TouchPointer {
            std::deque<TouchSample> pending;     // まだ見ていない標本
            std::map<int, TouchState> touching;  // 触れている物
            double lastTime = 0.0;               // 最後に見た標本の時刻
            std::size_t camera = 0;
            bool touch = false;                  // 押しているのは指
            bool rebase = false;                 // 標本を捨てた = 次の 1 つは長さに数えない
        };
        std::vector<TouchPointer> touchPointers;
        // このステップに起きたこと（起きた順。OnTouch が見る）。
        struct TouchEvent {
            int object = -1;
            std::size_t camera = 0;
            wizengine::editor::GrabSource source = wizengine::editor::GrabSource::Mouse;
            wizengine::editor::TouchGesture gesture = wizengine::editor::TouchGesture::Enter;
            double before = 0.0, after = 0.0;  // stroke: 足す前と後の長さ
        };
        std::vector<TouchEvent> touchEvents;
        // プレハブの写し（版が変わったときだけ取り直す。Scene::graphPrefabs）。
        std::uint64_t prefabVersion = ~std::uint64_t(0);
        std::vector<wizengine::editor::PrefabDesc> prefabs;
        // UI のノードの実行状態（SceneUiEvents.cpp）。
        struct UiPart {
            // このステップのクリック（collectUiClicks が毎ステップ入れ替える）。
            std::vector<wizengine::UiState::Click> clicks;
            // 動かせなかった SetUiProp の警告の文（同じ文は 1 回だけ LOGW。開始ごとに空）。
            std::set<std::string> warned;
            // SetUiProp のノード（graphRt_.assets の中を指す）→ 解いた性質と値（compileUiNodes）。
            std::map<const wizengine::editor::NodeDesc*, wizengine::ui::NodePropValue> compiled;
        };
        UiPart ui;
    };
    GraphRuntime graphRt_;
    // glTF のファイル → クリップの名前と長さ（PHYSICS。描画のモデルと同じく 1 回だけ読む）と、
    // MotionSwitch の通し番号（止めても 0 に戻さない = 描画が前の走行の物と取り違えない）。
    std::map<std::string, std::vector<wizengine::GltfClip>> motionFiles_;
    std::uint64_t motionSerial_ = 0;
    // マウスの入力のトリガー（runInputEvents）が見る一覧。INPUT スレッドが使う写しで、
    // graphRt_（PHYSICS 専用）とは別に持つ。graphVersion が変わったときだけ取り直す。
    struct InputGraph {
        std::mutex mutex;
        std::uint64_t version = ~std::uint64_t(0);
        std::vector<wizengine::editor::EventAssetDesc> assets;
        std::vector<GraphRuntime::Instance> instances;
    };
    InputGraph inputGraph_;
    // ステップの注文を cameraRigs_ へ写す（PHYSICS）。
    void publishCameraRigs();
    // RENDER スレッド専用: カメラごとの状態と、掛かる前のカメラの姿勢（止め
    // たらそこへ戻す = エディタの視点に戻る。姿勢が desc へ戻るのと同じ）。
    struct CameraRigState {
        bool engaged = false;
        std::uint64_t generation = 0;  // 掛けたときの rigGeneration_
        int behindObject = -1;         // 前フレームに後ろへ回った相手
        double lastTime = 0.0;         // steady_clock の秒
        double azimuth = 0.0, elevation = 0.0, radius = 0.0;
        double tx = 0.0, ty = 0.0, tz = 0.0;
    };
    std::vector<CameraRigState> rigState_;
    // 注文をこのフレームの姿勢（renderPoses_）でカメラへ当てる（RENDER）。
    void updateCameraRigs(const std::vector<BodyTransform>& poses,
                          const std::vector<CameraRig>& rigs,
                          std::uint64_t generation);

    // ---- XR カメラ（一人称のリグ。SceneXr.cpp）-------------------------------
    // RENDER スレッド（applyToRenderer の中 = objectsMutex_ を持っている）。XR の
    // カメラごとに、載っている物の姿勢（描画の補間済み）と足場（地面・テレインだけ。
    // 物 = 剛体・プレハブの部品とは当たらない）を渡してリグを 1 フレーム進める。やり直し
    // （generation が変わった = 開始・停止・Reset）なら設計の位置へ戻す。
    void updateXrRigs(const std::vector<BodyTransform>& poses, std::uint64_t generation);
    // cameraEditPose / moveCamera / rotateCamera の XR 版（XR でなければ false = 呼び手が
    // オービットで扱う）。位置 = 設計の目の位置（ワールド）、回転 = yaw だけ。
    bool xrEditPose(std::size_t index, wizengine::editor::Vec3d& pos,
                    wizengine::editor::Vec3d& rot) const;
    bool xrMove(std::size_t index, double x, double y, double z);
    bool xrRotate(std::size_t index, double yawDeg);
    std::vector<std::uint64_t> xrGeneration_;  // RENDER 専用: カメラごとに最後に見た世代
    double xrLastTime_ = -1.0;                 // RENDER 専用: 前のフレームの時刻

    // ---- マウスの掴み（PHYSICS スレッド）----------------------------------
    // 掴んだ時点のカメラからの奥行き。掴み直すたびに測り直す（held）ので、
    // 選択が残ったままカメラを回しても破綻しない。
    struct GrabDepth {
        bool valid = false;
        bool held = false;
        std::size_t sel = BoxController::kNone;
        double z = 0.0;
    };
    std::vector<GrabDepth> grabDepths_;
    // 引っぱり線（物理スレッドが書き、描画スレッドが読む）。
    struct GrabLine {
        std::atomic<bool> on{false};
        std::atomic<double> ax{0.0}, ay{0.0}, az{0.0};  // 物
        std::atomic<double> bx{0.0}, by{0.0}, bz{0.0};  // カーソルの指す点
    };
    std::vector<std::unique_ptr<GrabLine>> grabLines_;
    // カメラ台数ぶんの掴み用の配列を用意する（最初の 1 回）。
    void ensureGrabState();

    // ---- XR の手（SceneXrHands.cpp）---------------------------------------------
    // RENDER 専用: 手ごとの掴みとボタンの前の状態。
    struct XrHandHold {
        bool held = false;
        std::size_t index = 0;            // 掴んでいる物
        std::uint64_t generation = 0;     // 掴んだときの世代（変わったら離す）
        wizengine::xr::Vec3 relPos;       // 手のローカルでの物の位置
        wizengine::vehicle::Quat relRot;  // 手のローカルでの物の向き
        bool wasGrab = false;
        bool wasTeleport = false;
        bool aimValid = false;            // テレポートの狙いが着地できる
        wizengine::xr::Vec3 aimHit;       // その着地点
    };
    std::array<XrHandHold, 2> xrHold_{};
    // ---- XR の手のレイと UI の板（SceneXrUi.cpp。RENDER 専用）-----------------------
    // 手ごとの、板の上のボタンの押下（カメラのページのマウスの UiPointerInput::Cam と同じ形）。
    struct XrUiHand {
        bool wasTrigger = false;   // 前のフレームのトリガー
        bool captured = false;     // このトリガーの押下は UI が取った（離すまでテレポートしない）
        bool pressing = false;     // ボタンが押下を受け止めている
        wizengine::uihit::ButtonHit press;  // 押したボタン
        bool pressOver = false;    // 今もそのボタンの上にいる
        std::uint64_t pressEpoch = 0;       // 押したときの EditorState::modeEpoch
        wizengine::UiState::Generations pressGenerations;
    };
    // そのフレームの手のレイと板（updateXrHands が印とテレポートの判断に使う）。
    struct XrUiRay {
        bool onPlate = false;      // レイが板に当たっている
        bool overButton = false;   // ボタンの上
        bool pressed = false;      // ボタンを押している
        bool captured = false;     // トリガーは UI が取っている（テレポートしない）
        double distance = 0.0;     // 手から当たった点まで（m）
        wizengine::xr::Vec3 point;         // 当たった点（ワールド）
        wizengine::xr::Vec3 right, up;     // 板の right / up（印の輪を面に描く）
    };
    std::array<XrUiHand, 2> xrUi_{};
    wizengine::UiState::Snapshot xrUiSnap_;
    std::uint64_t xrUiKnown_ = 0;
    wizengine::UiState::NodeOverrideSet xrUiOverrides_;
    std::uint64_t xrUiOverridesVersion_ = 0;
    // 手のレイを板に当て、ボタンの hover / 押下 / クリックを UiState へ置く（updateXrHands の
    // 先頭、オブジェクト一覧のロックの外で呼ぶ）。holding[h] = その手が物を掴んでいる
    // （UI は指さない）。結果は out[2]。
    void updateXrUi(std::size_t camera, const wizengine::xr::HandInput hands[2],
                    bool simulating, const bool holding[2], XrUiRay out[2]);
    std::vector<std::size_t> xrHandBatches_;  // RENDER 専用: 手の印の太線バッチの番号
    // RENDER → PHYSICS: 手が掴んでいる物と目標（xrGrabMutex_ = 末端のロック）。
    struct XrGrabTarget {
        bool valid = false;
        std::size_t camera = 0;
        std::size_t index = 0;
        double pos[3] = {0, 0, 0};
        double rot[4] = {1, 0, 0, 0};  // w x y z
        double vel[3] = {0, 0, 0};
        double angVel[3] = {0, 0, 0};
        double time = 0.0;             // 書いた時刻（古い目標は使わない）
    };
    std::mutex xrGrabMutex_;
    // RENDER → PHYSICS: 最後に受け取った両手（handPoses。handMutex_ = 末端のロック）。
    struct HandSnapshot {
        HandPose hands[2];
        double time = -1.0e9;          // 受け取った時刻（steadyNowSeconds）と世代
        std::uint64_t generation = 0;
    };
    mutable std::mutex handMutex_;
    HandSnapshot handSnapshot_;
    std::atomic<std::size_t> viewerCamera_{0};
    std::array<XrGrabTarget, 2> xrGrabs_{};
    // PHYSICS: 手の掴みを OnGrab の候補に足す（runEventGraph）。
    void collectXrGrabs(std::vector<PointerGrab>& out);
    // ---- UI の板の付け先と HMD の頭（SceneUiPlane.cpp）------------------------------
    // 付け先 1 つ（名前 → 今の姿勢）。index は前に見つけた番号（次のフレームはそこから確かめる）。
    struct CanvasAnchor {
        std::string body;
        bool found = false;
        int index = -1;
        bool warned = false;   // 見つからない警告を出した（見つかったら下ろす）
        BodyTransform pose{0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0};
    };
    // PHYSICS: 名前 body の物（最初に一致した生きている物）の今の姿勢（latestPoses_、無ければ
    // 設計の置き場所）。無ければ false。付け先を替える編集が、見た目の場所を保つのに使う。
    bool bodyFrameByName(const std::string& body, scenemath::Vec3& pos,
                         scenemath::Quat& rot) const;
    // PHYSICS: world の板 canvas の付け先が before から今の値へ変わった（ui.set）とき、
    // ワールドでの置き場所と向きが変わらないように pos / euler を新しい付け先のローカルへ
    // 直す（カメラが載る物を替えるときと同じ = 見た目の位置を保つ）。新しい付け先の物が
    // 無ければ直さず、足す文（ステータス用）を返す。
    std::string keepCanvasPlaceOnRebody(int canvas, const wizengine::ui::CanvasDesc& before);
    // RENDER（applyToRenderer。オブジェクト一覧のロックの中・buildRenderFrame の後）:
    // 板が付いている物の名前を UiState から写し（変わったときだけ）、描くフレームの姿勢を引く。
    void refreshCanvasAnchors();
    // カメラ cameraIndex の「見る人」の基底（camera の板とビルボードの向きに使う）: HMD で
    // 見ているカメラで頭の姿勢が新しければ頭（setHmdHead）、それ以外はカメラの基底。
    // fromHead = 頭の姿勢を使ったか。
    scenemath::Basis viewBasis(std::size_t cameraIndex, bool* fromHead = nullptr) const;
    struct HmdHead {
        bool valid = false;
        std::size_t camera = 0;
        double pos[3] = {0.0, 0.0, 0.0};
        double rot[4] = {0.0, 0.0, 0.0, 1.0};  // x y z w
        bool floorLevel = true;
        double time = 0.0;  // 置いた時刻（steadyNowSeconds）
    };
    mutable std::mutex canvasAnchorMutex_;     // 末端のロック（付け先の一覧と頭）
    std::vector<CanvasAnchor> canvasAnchors_;
    HmdHead hmdHead_;
    std::uint64_t canvasAnchorVersion_ = 0;    // RENDER 専用: 名前を写したときの UiState の版

    // RENDER: テレポートの放物線（aim の始点と向き）。着地点・法線を返し、点の並びを
    // points に入れる。地面とテレインだけに当てる（objects のロックの中で呼ぶ）。
    bool xrTeleportArc(const wizengine::xr::Vec3& origin, const wizengine::xr::Vec3& dir,
                       std::vector<wizengine::xr::Vec3>& points, wizengine::xr::Vec3& hit,
                       wizengine::xr::Vec3& normal);
};
