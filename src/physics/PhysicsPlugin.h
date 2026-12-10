#pragma once

// 外部の物理エンジンを差し込むプラグインの約束（API）。
//
// config.json の physics.backend = "plugin" と physics.plugin = "<DLL / .so のパス>" で、
// 剛体と接触の計算を Chrono の代わりにプラグインへ任せる（描画・エディタ・イベントは
// 今までどおり Charon が持つ）。プラグインはこのヘッダだけを見て作る = Charon の
// 他のヘッダ（Chrono・Filament）に依存しない。
//
// 約束:
// - プラグインは C の名前で `wiz_physics_plugin_create` を出す（WIZ_PHYSICS_PLUGIN_EXPORT）。
//   Charon は自分の kApiVersion を渡し、合わなければプラグインは nullptr と理由を返す。
// - 境界を渡る値は下の POD 型と素の配列だけ（STL を渡さない = コンパイラや CRT の
//   版がずれても壊れにくい）。文字列はプラグインが持ち続けるもの（name など）か、
//   呼び手が渡す固定長のバッファ。
// - 座標は Charon と同じ: 右手系・Y が上・m・kg・s・rad。四元数は (w, x, y, z)。
// - ボディ番号は 0 から追加順。消しても詰めない（disableBody の後も番号は生きていて、
//   bodyPose は最後の姿勢を返す）。
// - スレッド: Charon は構築・シーンの読込を main スレッドで、step と実行中の操作を
//   物理スレッドで呼ぶ（同時には呼ばない）。読み取り（bodyPose など）は描画・
//   HTTP のスレッドからも来る。エンジンにスレッドの制約があればプラグインの中で吸収する。
// - 壊すのは World::destroy（プラグインの中で delete する = 割り当てと解放を同じ
//   モジュールで行う）。DLL は読んだら外さない（プロセスの終わりまで残す）。
// - 足りない機能（ジョイント・ソフトボディ・ケーブル・テレイン・流体など）は
//   Charon の側で作らずに断る。約束を広げたら kApiVersion を上げる。

#include <cstddef>

#if defined(_WIN32)
#define WIZ_PHYSICS_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define WIZ_PHYSICS_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace wizengine {
namespace physics {
namespace plugin {

constexpr int kApiVersion = 1;

struct Vec3 {
    double x = 0, y = 0, z = 0;
};
struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
};
struct Pose {
    Vec3 p;
    Quat q;
};

// ボディに足す当たり形状（ボディのローカル）。
enum class ShapeKind : int {
    Box = 0,       // size = 各辺の長さ
    Sphere = 1,    // size.x = 直径
    Cylinder = 2,  // 軸はローカル X。size.x = 長さ、size.y = 直径
};
struct Shape {
    ShapeKind kind = ShapeKind::Box;
    Vec3 size;
    Pose local;
};

struct Contact {
    std::size_t a = 0, b = 0;  // a < b のボディ番号
    double force = 0.0;        // 接触点の力の大きさ (N)
    double normalForce = 0.0;  // その法線成分 (N)
    Vec3 normal;               // a から b へ向く単位ベクトル
    double depth = 0.0;        // めり込み (m、正 = 重なり)
};

constexpr std::size_t kInvalidBody = static_cast<std::size_t>(-1);

class World {
public:
    // プラグインの中で delete する。
    virtual void destroy() = 0;

    // 表示名（ログ・/stats の engine）。プラグインが持ち続ける文字列。
    virtual const char* name() const = 0;

    // ---- 系 ----
    virtual void step(double dt) = 0;
    virtual double lastStepMs() const = 0;
    virtual void setGravity(const Vec3& g) = 0;
    virtual void setNumThreads(int threads) = 0;
    // 全ボディ共通の接触材質。rolling は転がり抵抗の係数（m、Chrono の rolling friction と
    // 同じ意味）、spinning は回転抵抗（同）。持たないエンジンは無視してよい。
    virtual void setSurfaceMaterial(float friction, float restitution) = 0;
    virtual void setRollingFriction(float rolling, float spinning) = 0;
    // 速度の減衰: v *= exp(-k dt)（Charon の Chrono 版と同じ式）。
    virtual void setDamping(double linearPerSecond, double angularPerSecond) = 0;

    // ---- ボディの追加（戻り値は番号、作れなければ kInvalidBody）----
    // density は kg/m^3（質量 = 密度 × 形の体積）。extras は追加の当たり形状。
    virtual std::size_t addBox(const Vec3& size, double density, const Pose& pose, bool fixed,
                               const Shape* extras, std::size_t extraCount) = 0;
    virtual std::size_t addSphere(double radius, double density, const Pose& pose, bool fixed,
                                  const Shape* extras, std::size_t extraCount) = 0;
    // 形の無いボディ（extras だけが当たる）。mass は kg。
    virtual std::size_t addFrame(double mass, const Pose& pose, bool fixed, const Shape* extras,
                                 std::size_t extraCount) = 0;
    // 凸包（点はボディのローカル）。ボディの原点 = pose（重心はエンジンが別に持つ）。
    virtual std::size_t addConvexHull(const Vec3* points, std::size_t pointCount, double mass,
                                      const Pose& pose, const Shape* extras,
                                      std::size_t extraCount) = 0;

    // ---- ボディ ----
    virtual std::size_t bodyCount() const = 0;
    virtual bool bodyActive(std::size_t id) const = 0;
    virtual void disableBody(std::size_t id) = 0;
    virtual Pose bodyPose(std::size_t id) const = 0;
    // 置き直す（速度は 0 にする）。
    virtual void placeBody(std::size_t id, const Pose& pose) = 0;
    // 固定する / 外す（固定するときは速度も 0）。
    virtual void setBodyFixed(std::size_t id, bool fixed) = 0;
    virtual bool bodyFixed(std::size_t id) const = 0;
    virtual double bodyMass(std::size_t id) const = 0;
    virtual Vec3 bodyVelocity(std::size_t id) const = 0;
    virtual Vec3 bodyAngularVelocity(std::size_t id) const = 0;
    virtual Vec3 bodyPointVelocity(std::size_t id, const Vec3& worldPoint) const = 0;
    virtual void setBodyVelocity(std::size_t id, const Vec3& linear, const Vec3& angular) = 0;
    // 力を次の 1 ステップのあいだ掛ける（固定の物には掛けない）。
    virtual void applyForce(std::size_t id, const Vec3& force) = 0;
    virtual void applyForceAtPoint(std::size_t id, const Vec3& force, const Vec3& worldPoint) = 0;

    // ---- 接触（直前の step の）----
    // 全部の数を返し、out に max 個まで書く。
    virtual std::size_t contacts(Contact* out, std::size_t max) const = 0;

protected:
    ~World() = default;  // destroy を通す
};

// プラグインが出す関数。失敗したら nullptr と、error に理由（UTF-8、errorSize まで）。
using CreateFn = World* (*)(int apiVersion, char* error, std::size_t errorSize);
constexpr const char* kCreateSymbol = "wiz_physics_plugin_create";

}  // namespace plugin
}  // namespace physics
}  // namespace wizengine
