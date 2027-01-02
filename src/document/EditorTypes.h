#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Ascii.h"
#include "core/AssetFileRule.h"
#include "core/Clamp.h"
#include "core/Guid.h"
#include "core/HexColor.h"
#include "core/Json.h"
#include "core/KeyName.h"
#include "core/MathConstants.h"
#include "core/PadState.h"
#include "core/SafeName.h"
#include "core/SceneLimits.h"
#include "core/Utf8.h"
#include "core/Vec3d.h"
#include "formula/Formula.h"
#include "vehicle/VehicleTypes.h"
#include "xr/XrTypes.h"

// エディタモードが編集する「シーン文書」の型。
//
// ここにあるのは値だけ（Chrono も Filament も出てこない）ので、物理・描画・
// HTTP のどのスレッドからも安全にコピーできる。実体の生成は Scene が行い、
// この記述子はその「設計図」にあたる:
//
//   BodyDesc  … 1個の剛体（形・大きさ・置いた場所・質量・色）
//   JointDesc … 2個の剛体をつなぐ拘束
//   SimSettings … シミュレート側の設定（重力・摩擦・レート等）
//
// 保存/読み込みは全部この型の JSON 化で済ませる（assets/scenes/*.json）。
namespace wizengine {
namespace editor {

// core へ移した汎用の部品の旧名（editor:: / ed:: の呼び手のため。定義は core の
// 1 か所だけ。新しいコードは core の名前を使う）。
using wizengine::assetFileAllowed;
using wizengine::clampAngleDegrees;
using wizengine::jsonBool;
using wizengine::jsonInt;
using wizengine::jsonNumber;
using wizengine::jsonString;
using wizengine::kMaxCameraSlots;
using wizengine::kPlacementMaxMeters;
using wizengine::stringList;
using wizengine::Vec3d;

// ブラウザが XML のモーダルから直接送る文書（edit.xml のシーン全体と edit.ui.xml の
// UI の中身）の上限（バイト）。
inline constexpr std::size_t kMaxXmlEditBytes = std::size_t(1024) * 1024;

// エディタ（配置・設計）とシミュレート（実行）の2モード。
enum class AppMode { Editor, Simulate };

inline const char* modeName(AppMode m) {
    return m == AppMode::Editor ? "editor" : "simulate";
}
inline AppMode modeFromName(const std::string& s, AppMode fallback) {
    if (s == "editor") return AppMode::Editor;
    if (s == "simulate" || s == "sim" || s == "play") return AppMode::Simulate;
    return fallback;
}

// 剛体の形。Model は glTF モデル（シーン文書の <asset> 節で相対パスを宣言し、
// BodyDesc::mesh が名前で参照する）。Box / Sphere は組み込みメッシュ。
// None = geom を持たない（MJCF の geom 無し body）。見た目も当たり判定も
// 付いているプレハブの部品だけで、ボディ自身は「部品の集合の原点 + 質量」の
// フレーム。階段（全体が収まる箱の中心を原点にした部品の集合）が使う。
// Trimesh は**当たり判定だけ**の値（<geom type="mesh" collision="trimesh">）:
// glTF の三角形をそのまま Chrono の静的メッシュ（Bullet の三角メッシュ）に
// する。凸包では表せない凹形状（器・トンネル・地形）に使う。見た目の
// shape には使えない（clampBody が Model へ倒す）。動く物には重いので
// 固定の物に向く。
enum class ShapeKind { Box, Sphere, Model, None, Trimesh };

inline const char* shapeName(ShapeKind s) {
    switch (s) {
        case ShapeKind::Sphere: return "sphere";
        case ShapeKind::Model: return "model";
        case ShapeKind::None: return "none";
        case ShapeKind::Trimesh: return "trimesh";
        case ShapeKind::Box: break;
    }
    return "box";
}
inline ShapeKind shapeFromName(const std::string& s, ShapeKind fallback) {
    if (s == "trimesh") return ShapeKind::Trimesh;
    if (s == "box") return ShapeKind::Box;
    if (s == "sphere") return ShapeKind::Sphere;
    if (s == "model") return ShapeKind::Model;
    if (s == "none") return ShapeKind::None;
    return fallback;
}

// 拘束の種類。Chrono の対応クラスは PhysicsWorld::addJoint を参照。
//   Fixed / Revolute / Spherical / Prismatic / Distance … 従来の 5 種
//   Universal   … 自在継手（十字軸。axis = シャフトの向き）
//   Cylindrical … 軸まわりの回転 + 軸方向のスライド
//   Planar      … 平面上の移動と面内の回転（axis = 面の法線）
//   PointLine   … 点を線に載せる（axis = 線の向き。回転は自由）
//   PointPlane  … 点を面に載せる（axis = 面の法線。回転は自由）
//   Gear        … 2 本のシャフトを歯車で結ぶ（ratio。anchor2 / axis2 が 2 本目。
//                  epicyclic = シャフト 1 の歯車がシャフト 2 の内歯車にかみ合う =
//                  遊星歯車のリングギヤ）
//   Screw       … ねじ（axis まわりの回転が pitch [m/回転] の前進になる）
//   Spring      … 2 点間のばね・ダンパ（拘束ではなく力。stiffness / damping）
//   Bushing     … ゴムブッシュ（ChLoadBodyBodyBushingMate。並進 3 軸の
//                  stiffness / damping と回転 3 軸の rotStiffness / rotDamping。
//                  拘束ではなく荷重 = ChLoad なので Core バックエンド専用）
//   SlideUniversal … 直動 + 自在継手（axis に沿った並進と axis に直交する 2 つの回転が自由、
//                  axis まわりのねじれは止める。並進の 0 は張った位置、range は m）
//   Spline      … 点列（points、ワールド）を通る 3 次の補間曲線に沿って bodyA を動かす（anchor が
//                  曲線の上、axis が接線の向き。曲線に沿う並進と接線まわりの回転が自由、twist="lock"
//                  でその回転も止める）。bodyB は地面か固定のボディ。モータは speed（m/s、axis の
//                  向きで正）、range は曲線の端から外へ出られる長さ (m)。外部の物理プラグイン専用
//   Rope        … 点列（points、ワールド）を順に通る縄。点ごとに via（world / body1 / body2）の
//                  ものに付いて一緒に動き、区間の長さの和が distance（0 = 張ったときの和）を超えない
//                  よう引くだけ（たるめる、押さない）。途中の点は摩擦なしで滑るアイ / 滑車。
//                  外部の物理プラグイン専用
enum class JointKind {
    Fixed, Revolute, Spherical, Prismatic, Distance,
    Universal, Cylindrical, Planar, PointLine, PointPlane, Gear, Screw, Spring,
    Bushing, SlideUniversal, Spline, Rope
};

inline const char* jointName(JointKind k) {
    switch (k) {
        case JointKind::Fixed: return "fixed";
        case JointKind::Spherical: return "spherical";
        case JointKind::Prismatic: return "prismatic";
        case JointKind::Distance: return "distance";
        case JointKind::Universal: return "universal";
        case JointKind::Cylindrical: return "cylindrical";
        case JointKind::Planar: return "planar";
        case JointKind::PointLine: return "pointLine";
        case JointKind::PointPlane: return "pointPlane";
        case JointKind::Gear: return "gear";
        case JointKind::Screw: return "screw";
        case JointKind::Spring: return "spring";
        case JointKind::Bushing: return "bushing";
        case JointKind::SlideUniversal: return "slideUniversal";
        case JointKind::Spline: return "spline";
        case JointKind::Rope: return "rope";
        case JointKind::Revolute: break;
    }
    return "revolute";
}
inline JointKind jointFromName(const std::string& s, JointKind fallback) {
    if (s == "fixed") return JointKind::Fixed;
    if (s == "revolute" || s == "hinge") return JointKind::Revolute;
    if (s == "spherical" || s == "ball") return JointKind::Spherical;
    if (s == "prismatic" || s == "slider") return JointKind::Prismatic;
    if (s == "distance" || s == "rod") return JointKind::Distance;
    if (s == "universal") return JointKind::Universal;
    if (s == "cylindrical") return JointKind::Cylindrical;
    if (s == "planar" || s == "plane") return JointKind::Planar;
    if (s == "pointLine" || s == "pointline") return JointKind::PointLine;
    if (s == "pointPlane" || s == "pointplane") return JointKind::PointPlane;
    if (s == "gear") return JointKind::Gear;
    if (s == "screw") return JointKind::Screw;
    if (s == "spring") return JointKind::Spring;
    if (s == "bushing") return JointKind::Bushing;
    if (s == "slideUniversal" || s == "slideuniversal") return JointKind::SlideUniversal;
    if (s == "spline") return JointKind::Spline;
    if (s == "rope") return JointKind::Rope;
    return fallback;
}

// ジョイントの駆動（モータ）。Revolute と Prismatic にだけ付く。Chrono の
// ChLinkMotorRotation* / ChLinkMotorLinear* で、拘束ごと置き換わる
// （リミットは付かない = 速度・角度モータはトルク無制限の拘束型）。
//   Speed    … 目標の角速度 (deg/s) / 速度 (m/s)
//   Position … 目標の角度 (deg) / 位置 (m)（開始姿勢からの相対）
//   Force    … 一定のトルク (N·m) / 力 (N)
enum class MotorMode { None, Speed, Position, Force };

inline const char* motorModeName(MotorMode m) {
    switch (m) {
        case MotorMode::Speed: return "speed";
        case MotorMode::Position: return "position";
        case MotorMode::Force: return "force";
        case MotorMode::None: break;
    }
    return "none";
}
inline MotorMode motorModeFromName(const std::string& s, MotorMode fallback) {
    if (s == "none" || s.empty()) return MotorMode::None;
    if (s == "speed" || s == "velocity") return MotorMode::Speed;
    if (s == "position" || s == "angle") return MotorMode::Position;
    if (s == "force" || s == "torque") return MotorMode::Force;
    return fallback;
}

// 選択中のオブジェクトに出すギズモ（Unity の W / E / R に相当）。
enum class GizmoMode { Translate, Rotate, Scale };
// 軸の向きをワールドに合わせるか、オブジェクト自身の向きに合わせるか。
enum class GizmoSpace { World, Local };

inline const char* gizmoModeName(GizmoMode m) {
    switch (m) {
        case GizmoMode::Rotate: return "rotate";
        case GizmoMode::Scale: return "scale";
        case GizmoMode::Translate: break;
    }
    return "translate";
}
inline GizmoMode gizmoModeFromName(const std::string& s, GizmoMode fallback) {
    if (s == "translate" || s == "move") return GizmoMode::Translate;
    if (s == "rotate") return GizmoMode::Rotate;
    if (s == "scale") return GizmoMode::Scale;
    return fallback;
}
inline const char* gizmoSpaceName(GizmoSpace s) {
    return s == GizmoSpace::Local ? "local" : "world";
}
inline GizmoSpace gizmoSpaceFromName(const std::string& s, GizmoSpace fallback) {
    if (s == "world" || s == "global") return GizmoSpace::World;
    if (s == "local" || s == "self") return GizmoSpace::Local;
    return fallback;
}

// 画面に重ねる目印（World タブの「表示」）。ギズモの設定と一緒に運ぶが、これだけは
// **シーンに保存する**（<visual> の <marks>。既定値と同じ項目は書かない）。
// 映るのはエディタカメラだけ（ジョイントの線だけは全ビュー）。
struct ViewMarks {
    // Y=0 の格子グリッド（エディタ中の置き場の目印）と間隔 (m)。
    bool grid = true;
    double gridStep = 1.0;
    // ライト / カメラの線画アイコン（エディタ中）。false でも選択中の 1 個は出す。
    bool icons = true;
    // ジョイントの線（A → アンカー → B）。機構の多いシーン（V6 など）では
    // 線が部品に重なって見づらいので消せるようにする。描くのはサーバー
    // （全ビュー共通）なので、エディタ / シミュレートとも同じ設定に従う。
    bool jointLines = true;
    // 物理の目印（DebugMarksComponent）: 重心・接触点と力・当たり判定の枠。
    bool centers = false;
    bool contacts = false;
    bool colliders = false;
};

// ギズモの設定。ブラウザの Inspector タブから変える。
struct GizmoSettings {
    GizmoMode mode = GizmoMode::Translate;
    GizmoSpace space = GizmoSpace::World;
    bool snap = false;
    // スナップの移動を、動かし始めからの差分ではなくワールドの座標そのものの倍数に揃える。
    bool snapGrid = false;
    double moveStep = 0.25;   // m
    double rotateStep = 15.0; // 度
    double scaleStep = 0.1;   // 倍率ではなく寸法の刻み (m)
    ViewMarks marks;          // 画面に重ねる目印（ここだけシーンに保存する）
};

struct Color3 {
    float r = 0.80f, g = 0.36f, b = 0.18f;
};

// glTF モデルのアセット宣言（シーン文書の <asset><mesh .../>）。file は
// assets/ からの相対パス（".." や絶対パスは読み込みで弾く）。scale はモデル
// 単位からメートルへの素の倍率で、当たり判定の寸法（BodyDesc::size）とは
// 独立 - 見た目はアーティストの出力そのまま、当たりはエディタで決める。
struct MeshAssetDesc {
    std::string name;
    std::string file;
    double scale = 1.0;
};

// 1個の剛体の設計値。position/rotation は「エディタで置いた姿勢」で、
// シミュレートを止めるとここに戻る（＝オーサリング状態は壊れない）。
// ---- プレハブ（見た目の部品の階層）------------------------------------------
// Unity の prefab に相当する「部品の集合」。部品は物理ボディではなく、付け先の
// オブジェクト（車体）に固定されて動く見た目の子。socket を書いた部品は
// 車輪が動かす（"wheel:<車輪の名前>" = その <wheel> の姿勢に付いていく）。
// 文書では <asset> の <prefab name> と、<body> の <prefab name/>（付け先）。
// collide を立てた部品（箱 / 球、車体に固定のものだけ）は、付け先のボディの
// 当たり形状に**足される**（Chrono の複合形状 = 1 ボディに複数の形）。
// 質量・慣性は元の <geom> のまま。階段のように「固定の箱を並べた物」を
// 1 つのオブジェクトにする用途（グローバルのプレハブ assets/prefabs/stairs.xml）。
enum class PartKind { Box, Sphere, Cylinder, Mesh };

inline const char* partKindName(PartKind k) {
    switch (k) {
        case PartKind::Sphere: return "sphere";
        case PartKind::Cylinder: return "cylinder";
        case PartKind::Mesh: return "mesh";
        case PartKind::Box: break;
    }
    return "box";
}
inline PartKind partKindFromName(const std::string& s, PartKind fallback) {
    if (s == "box") return PartKind::Box;
    if (s == "sphere") return PartKind::Sphere;
    if (s == "cylinder") return PartKind::Cylinder;
    if (s == "mesh" || s == "model") return PartKind::Mesh;
    return fallback;
}

// ---- 材質（フォトリアル描画のための PBR パラメータ）--------------------------
// 色（baseColor）が「何色か」なら、ここにあるのは「どう光るか」。値は
// Filament の lit マテリアルのパラメータそのままで、文書では <geom> /
// <part> の属性（rgba の隣）に書く。既定値は従来の見た目（roughness 0.75 の
// 誘電体）と同じなので、書いていない文書の見た目は変わらない。
//
//   roughness   0 = 鏡のようにくっきり映る、1 = つや消し。金属でも誘電体でも
//               「反射のぼけ具合」を決める、いちばん効く値
//   metallic    0 = 誘電体（プラ・木・石・塗装）、1 = 金属（鉄・アルミ）。
//               中間の値に物理的な意味は無い（層構造の近似としてのみ）
//   reflectance 誘電体の垂直反射率。0.5 = 4%（ほとんどの物質）、水 0.35、
//               宝石 0.7 くらい。metallic=1 では使われない
//   clearCoat   透明な上塗りの層（車の塗装・ニス・濡れた表面）。0 = 無し
//   emissive    自己発光（baseColor の何倍を足すか）。ブルームの光源になる
struct MaterialDesc {
    double roughness = 0.75;
    double metallic = 0.0;
    double reflectance = 0.5;
    double clearCoat = 0.0;
    double clearCoatRoughness = 0.03;
    double emissive = 0.0;
};

// 粗さ（roughness）の下限。物体の材質・地面・テレイン全体・テレインの層が
// 共通で使う。0 でないのは、完全な 0 はハイライトが 1 ピクセルになって派手に
// ちらつくため。
constexpr double kRoughnessMin = 0.02;

// 有限でない値（NaN と ±∞）は既定値（MaterialDesc の初期値）。
inline MaterialDesc clampMaterial(MaterialDesc m) {
    const MaterialDesc d;
    const auto cl = clampOrFallback;
    m.roughness = cl(m.roughness, kRoughnessMin, 1.0, d.roughness);
    m.metallic = cl(m.metallic, 0.0, 1.0, d.metallic);
    m.reflectance = cl(m.reflectance, 0.0, 1.0, d.reflectance);
    m.clearCoat = cl(m.clearCoat, 0.0, 1.0, d.clearCoat);
    m.clearCoatRoughness = cl(m.clearCoatRoughness, 0.0, 1.0, d.clearCoatRoughness);
    m.emissive = cl(m.emissive, 0.0, 100.0, d.emissive);
    return m;
}

inline bool operator==(const MaterialDesc& a, const MaterialDesc& b) {
    return a.roughness == b.roughness && a.metallic == b.metallic &&
           a.reflectance == b.reflectance && a.clearCoat == b.clearCoat &&
           a.clearCoatRoughness == b.clearCoatRoughness &&
           a.emissive == b.emissive;
}
inline bool operator!=(const MaterialDesc& a, const MaterialDesc& b) {
    return !(a == b);
}

struct PartDesc {
    std::string name;
    PartKind kind = PartKind::Box;
    std::string mesh;             // Mesh のとき: <asset> の <mesh> の名前
    Vec3d position{0.0, 0.0, 0.0};  // 親（車体 / ソケット）ローカル
    Vec3d rotation{0.0, 0.0, 0.0};  // オイラー角（度）
    // Box: 各辺の長さ。Sphere: 直径（x）。Cylinder: 長さ（x、軸は X）と
    // 直径（y）。Mesh: 倍率（x。モデルの <mesh scale> にさらに掛かる）。
    Vec3d size{0.5, 0.5, 0.5};
    Color3 color;
    MaterialDesc material;        // 材質（PBR）。車の塗装（clearCoat）など
    std::string socket;           // "" = 車体に固定。"wheel:fl" など
    // 当たり判定を持つ（付け先のボディの複合形状に足す）。箱 / 球で socket が
    // 空のものだけ有効（clampPart が他を false に落とす）。
    bool collide = false;
    // 描くか（文書は <part visible="false">）。false は当たり判定だけの部品（壁や
    // 床の箱を、見た目のメッシュに重ねて置く）。プレハブの編集中だけは見せる。
    bool visible = true;
    // Mesh のとき: 繰り返し流す glTF のアニメーション（クリップ）の名前。空 = 静止。大文字小文字の
    // 違いは一致とみなす。Mesh 以外では使わない（文書にも書かない。mesh と同じ扱い）。
    std::string anim;
};
// PartDesc::anim の上限（バイト。UTF-8 の字の途中では切らない）。
constexpr std::size_t kMaxPartAnimBytes = 128;

struct PrefabDesc {
    std::string name;
    std::vector<PartDesc> parts;
    // グローバル（ライブラリ）のプレハブなら assets/ 相対のファイル名
    // （"prefabs/<名前>.xml"）。シーンの XML は <prefab name file/> の参照だけ。
    // 空 = このシーン専用。
    std::string file;
};

// "wheel:<車輪の名前>" を読む（名前は英数字と _ -）。以前の "wheel:<軸>:<L|R>" は、
// 以前の <vehicle> を読み替えた車輪の名前 "<軸><L|R>" として返す（vehicleFromLegacyXml と
// 同じ規則）。違う書式なら false。
inline bool parseWheelSocket(const std::string& socket, std::string& wheel) {
    if (socket.rfind("wheel:", 0) != 0 || socket.size() <= 6) return false;
    const std::string rest = socket.substr(6);
    const std::size_t sep = rest.find(':');
    if (sep != std::string::npos) {
        const std::string a = rest.substr(0, sep);
        if (a.empty() || sep + 2 != rest.size()) return false;
        for (const char c : a) {
            if (c < '0' || c > '9') return false;
        }
        const char sc = rest[sep + 1];
        if (sc != 'L' && sc != 'l' && sc != 'R' && sc != 'r') return false;
        wheel = a + ((sc == 'L' || sc == 'l') ? "L" : "R");
        return true;
    }
    for (const char c : rest) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    wheel = rest;
    return true;
}

// ---- ソフトボディ -----------------------------------------------------------
// 質点ばね方式のソフトボディ（<body> の中の <soft> 節）。hasSoft の
// オブジェクトは剛体 1 個ではなく、形（箱 / 球）を 1 軸 resolution 個の
// 粒子（Chrono の小さな剛体）で埋め、隣どうしをばねで結んだ集合になる。
// 質量は粒子へ等分、当たり判定は粒子の球、見た目は表面粒子を結んだ
// 変形メッシュ。格子の作り方は scene/SoftLattice.h、ばねの解き方は
// PhysicsWorld::addSoftBody。
struct SoftDesc {
    int resolution = 4;          // 1 軸あたりの粒子数（2〜8。粒子は n^3 個）
    double stiffness = 4000.0;   // 硬さ = 弾性率相当 (Pa)。k = stiffness × 格子間隔
    double damping = 0.3;        // ばねの減衰比（1 = 臨界減衰）
    double shear = 1.0;          // せん断ばね（対角線）の倍率。0 で無し
    double bend = 0.5;           // 曲げばね（1 個おき）の倍率。0 で無し
    int iterations = 2;          // 1 ステップあたりのばね反復（ガウス・ザイデル）
    // 四面体のソフトボディ（<soft type="tetra">、物理プラグインの約束 v46）。tets が空で
    // なければ格子ではなく、ボディのローカルの頂点（3 個で 1 点）と四面体（4 個で 1 つの頂点番号）
    // の連続体（有限要素）としてプラグインへ渡す。組み込みの物理は作れず剛体へ倒す（警告）。
    // 上の格子の欄は使わない。young はヤング率 (Pa)、poisson はポアソン比、density は kg/m^3、
    // dampingTime は内部の減衰の時間 (s、負ならエンジンの既定)。
    std::vector<double> tetVertices;
    std::vector<int> tets;
    double young = 1.0e6;
    double poisson = 0.3;
    double density = 1000.0;
    double dampingTime = -1.0;
    bool isTetra() const { return !tets.empty(); }
};

// ソフトボディの常識的な範囲。粒子数は n^3 で効くので上限を低めに置く
// （8 で 512 粒子）。有限でない値（NaN と ±∞）は既定値（SoftDesc の初期値）。
inline SoftDesc clampSoft(SoftDesc s) {
    const SoftDesc d;
    const auto cl = clampOrFallback;
    if (s.resolution < 2) s.resolution = 2;
    if (s.resolution > 8) s.resolution = 8;
    s.stiffness = cl(s.stiffness, 1.0, 1.0e7, d.stiffness);
    s.damping = cl(s.damping, 0.0, 5.0, d.damping);
    s.shear = cl(s.shear, 0.0, 4.0, d.shear);
    s.bend = cl(s.bend, 0.0, 4.0, d.bend);
    if (s.iterations < 1) s.iterations = 1;
    if (s.iterations > 10) s.iterations = 10;
    // 四面体: 範囲外の頂点番号の四面体・端数の数は捨てる。
    if (s.isTetra()) {
        s.tetVertices.resize(s.tetVertices.size() / 3 * 3);
        const int nv = int(s.tetVertices.size() / 3);
        std::vector<int> kept;
        for (std::size_t i = 0; i + 3 < s.tets.size(); i += 4) {
            bool ok = true;
            for (std::size_t k = 0; k < 4; ++k) ok = ok && s.tets[i + k] >= 0 && s.tets[i + k] < nv;
            if (ok) kept.insert(kept.end(), s.tets.begin() + long(i), s.tets.begin() + long(i) + 4);
        }
        s.tets = std::move(kept);
        s.young = cl(s.young, 1.0, 1.0e12, d.young);
        s.poisson = cl(s.poisson, 0.0, 0.49, d.poisson);
        s.density = cl(s.density, 1.0, 1.0e5, d.density);
        if (!std::isfinite(s.dampingTime)) s.dampingTime = d.dampingTime;
    }
    return s;
}

inline bool operator==(const SoftDesc& a, const SoftDesc& b) {
    return a.resolution == b.resolution && a.stiffness == b.stiffness &&
           a.damping == b.damping && a.shear == b.shear && a.bend == b.bend &&
           a.iterations == b.iterations && a.tetVertices == b.tetVertices && a.tets == b.tets &&
           a.young == b.young && a.poisson == b.poisson && a.density == b.density &&
           a.dampingTime == b.dampingTime;
}
inline bool operator!=(const SoftDesc& a, const SoftDesc& b) { return !(a == b); }

// ---- 接触の物性（ボディごと）-----------------------------------------------
// 負の値は「シーンの設定（<option friction restitution>）を使う」。既定は
// 全部シーン任せなので、触っていない物のファイルには何も出ない
// （材質 MaterialDesc と同じ流儀）。cohesion（粘着、N）だけは既定 0 =
// 無し。Chrono の ChContactMaterialNSC をボディごとに 1 個持つ。
struct SurfaceDesc {
    float friction = -1.0f;     // 滑り摩擦係数（-1 = シーン設定）
    float restitution = -1.0f;  // 反発係数（-1 = シーン設定）
    float rolling = -1.0f;      // 転がり摩擦（-1 = シーン既定 kRollingFriction）
    float cohesion = 0.0f;      // 粘着力 (N)。0 = 無し
    float cohesionDist = 0.0f;  // 粘着が効く重なりの距離 (m)。0 = エンジンの既定（約束 v56）
    // SMC（ペナルティ法）のときだけ効く: ヤング率 (Pa) とポアソン比
    // （-1 = シーン設定 SimSettings::young / poisson）。NSC では無視。
    float young = -1.0f;
    float poisson = -1.0f;
    // 面の速度（m/s、ボディの座標）。触れた物を、この面が動いているものとして摩擦で運ぶ
    // （コンベア）。0 = 無し。物理プラグインだけが効かせ、組み込みの物理は警告して無視する。
    Vec3d velocity{0.0, 0.0, 0.0};
    // 折れ線に沿う面の速度（コンベアの経路・履帯）。path（ボディの座標 m、2 点以上）を順につないだ
    // 折れ線の、接触点に一番近い線分の向き x pathSpeed（m/s、負 = 逆向き）が面の速度になる
    // （意味は physics/PhysicsPlugin.h の setBodySurfacePath）。2 点以上ある間は velocity の代わりに効く。
    // 物理プラグインだけが効かせ、組み込みの物理は警告して無視する。
    std::vector<Vec3d> path;
    double pathSpeed = 0.0;
    // 回転の面の速度（回る円盤・ターンテーブル）。spin（度毎秒、ボディの座標）で spinCenter（ボディの座標 m）を
    // 通る軸まわりに回る面として、接触点 p の面の速度を spin x (p - spinCenter) にする。spinRadius（m）> 0 なら
    // 軸からの距離が spinRadius 以上の点は 0（0 = 限りなし）。意味は physics/PhysicsPlugin.h の setBodySurfaceSpin。
    // spin が零でない間は velocity の代わりに効く（path があれば path が先）。物理プラグインだけが効かせる。
    Vec3d spin{0.0, 0.0, 0.0};
    Vec3d spinCenter{0.0, 0.0, 0.0};
    double spinRadius = 0.0;
    // 摩擦モデル（物理プラグインだけが効かせ、組み込みの物理は警告して無視する。意味は
    // physics/PhysicsPlugin.h の FrictionModel）。frictionModel: 0 = 既定 / 1 = 円錐 / 2 = 箱 /
    // 3 = 法線力に合わせる箱。frictionSolve: 0 = 既定 / 1 = 直接 / 2 = 反復 / 3 = 両方。
    // frictionNormal: 上限に使う法線力を固定 (N、負 = 解いた法線力)。frictionDir: 箱の 1 本目の軸
    // （ボディの座標、零 = エンジン任せ）。friction2: 2 本目の軸の摩擦係数（負 = μ と同じ）。
    // slipVisc / slipVisc2: 1 本目 / 2 本目の軸の摩擦の柔らかさ（接触点 1 つ・1 N あたりの滑りの速さ
    // m/(N s)、負 = エンジンの既定）。この 3 つは物理プラグインの任意の機能（向きで違う摩擦）。
    int frictionModel = 0;
    int frictionSolve = 0;
    float frictionNormal = -1.0f;
    Vec3d frictionDir{0.0, 0.0, 0.0};
    float friction2 = -1.0f;
    float slipVisc = -1.0f;
    float slipVisc2 = -1.0f;
    // 接触点の間引きの細かさ（物理プラグインだけが効かせる。意味は physics/PhysicsPlugin.h の
    // setBodyContactReduction）。このボディの全部の形の接触点をまとめて間引く。0 = 間引かない。
    int contactReduce = 0;
};
// 摩擦モデルのどれかの欄が既定でないか（プラグインへ渡す必要があるか）。
inline bool surfaceHasFrictionModel(const SurfaceDesc& s) {
    return s.frictionModel != 0 || s.frictionSolve != 0 || s.frictionNormal > 0.0f ||
           s.frictionDir.x != 0.0 || s.frictionDir.y != 0.0 || s.frictionDir.z != 0.0 ||
           s.friction2 >= 0.0f || s.slipVisc >= 0.0f || s.slipVisc2 >= 0.0f;
}
// 有限でない値（NaN と ±∞）は既定値（SurfaceDesc の初期値 = シーン設定 / 粘着 0）。
inline SurfaceDesc clampSurface(SurfaceDesc s) {
    const SurfaceDesc d;
    const auto cl = clampFloatOrFallback;
    if (s.friction >= 0.0f) s.friction = cl(s.friction, 0.0f, 2.0f, d.friction);
    else s.friction = -1.0f;
    // 反発係数は 1 を超えてもよい（跳ねるたびに速くなる接触。外部の物理プラグインに渡すサンプルが
    // 2.0 を使う）。上限 4。組み込みの物理は ContactMaterials で 1 に頭打ちにする。
    if (s.restitution >= 0.0f) s.restitution = cl(s.restitution, 0.0f, 4.0f, d.restitution);
    else s.restitution = -1.0f;
    if (s.rolling >= 0.0f) s.rolling = cl(s.rolling, 0.0f, 1.0f, d.rolling);
    else s.rolling = -1.0f;
    s.cohesion = cl(s.cohesion, 0.0f, 100000.0f, d.cohesion);
    s.cohesionDist = cl(s.cohesionDist, 0.0f, 1.0f, d.cohesionDist);
    if (s.young >= 0.0f) s.young = cl(s.young, 1000.0f, 1.0e12f, d.young);
    else s.young = -1.0f;
    if (s.poisson >= 0.0f) s.poisson = cl(s.poisson, 0.0f, 0.49f, d.poisson);
    else s.poisson = -1.0f;
    for (double* v : {&s.velocity.x, &s.velocity.y, &s.velocity.z}) {
        *v = std::isfinite(*v) ? std::clamp(*v, -100.0, 100.0) : 0.0;
    }
    s.frictionModel = std::clamp(s.frictionModel, 0, 3);
    s.frictionSolve = std::clamp(s.frictionSolve, 0, 3);
    if (s.frictionNormal > 0.0f) s.frictionNormal = cl(s.frictionNormal, 0.0f, 1.0e9f, d.frictionNormal);
    else s.frictionNormal = -1.0f;
    for (double* v : {&s.frictionDir.x, &s.frictionDir.y, &s.frictionDir.z}) {
        *v = std::isfinite(*v) ? std::clamp(*v, -1.0e3, 1.0e3) : 0.0;
    }
    if (s.friction2 >= 0.0f) s.friction2 = cl(s.friction2, 0.0f, 2.0f, d.friction2);
    else s.friction2 = -1.0f;
    for (float* v : {&s.slipVisc, &s.slipVisc2}) {
        if (*v >= 0.0f) *v = cl(*v, 0.0f, 1.0f, -1.0f);
        else *v = -1.0f;
    }
    s.contactReduce = std::clamp(s.contactReduce, 0, 64);
    {
        std::vector<Vec3d> keep;
        for (const auto& p : s.path) {
            if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) keep.push_back(p);
        }
        s.path.swap(keep);
    }
    s.pathSpeed = std::isfinite(s.pathSpeed) ? std::clamp(s.pathSpeed, -100.0, 100.0) : 0.0;
    auto finiteOr0 = [](Vec3d v) {
        return (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)) ? v : Vec3d{0.0, 0.0, 0.0};
    };
    s.spin = finiteOr0(s.spin);
    s.spin.x = std::clamp(s.spin.x, -36000.0, 36000.0);
    s.spin.y = std::clamp(s.spin.y, -36000.0, 36000.0);
    s.spin.z = std::clamp(s.spin.z, -36000.0, 36000.0);
    s.spinCenter = finiteOr0(s.spinCenter);
    s.spinRadius = std::isfinite(s.spinRadius) ? std::max(0.0, s.spinRadius) : 0.0;
    return s;
}
inline bool operator==(const SurfaceDesc& a, const SurfaceDesc& b) {
    return a.friction == b.friction && a.restitution == b.restitution &&
           a.rolling == b.rolling && a.cohesion == b.cohesion && a.cohesionDist == b.cohesionDist &&
           a.young == b.young && a.poisson == b.poisson && a.velocity.x == b.velocity.x &&
           a.velocity.y == b.velocity.y && a.velocity.z == b.velocity.z &&
           a.frictionModel == b.frictionModel && a.frictionSolve == b.frictionSolve &&
           a.frictionNormal == b.frictionNormal && a.frictionDir.x == b.frictionDir.x &&
           a.frictionDir.y == b.frictionDir.y && a.frictionDir.z == b.frictionDir.z &&
           a.friction2 == b.friction2 && a.slipVisc == b.slipVisc && a.slipVisc2 == b.slipVisc2 &&
           a.contactReduce == b.contactReduce && a.pathSpeed == b.pathSpeed &&
           a.spin.x == b.spin.x && a.spin.y == b.spin.y && a.spin.z == b.spin.z &&
           a.spinCenter.x == b.spinCenter.x && a.spinCenter.y == b.spinCenter.y &&
           a.spinCenter.z == b.spinCenter.z && a.spinRadius == b.spinRadius &&
           a.path.size() == b.path.size() &&
           std::equal(a.path.begin(), a.path.end(), b.path.begin(),
                      [](const Vec3d& p, const Vec3d& q) {
                          return p.x == q.x && p.y == q.y && p.z == q.z;
                      });
}
inline bool surfaceHasVelocity(const SurfaceDesc& s) {
    return s.velocity.x != 0.0 || s.velocity.y != 0.0 || s.velocity.z != 0.0;
}
inline bool surfaceHasSpin(const SurfaceDesc& s) {
    return s.spin.x != 0.0 || s.spin.y != 0.0 || s.spin.z != 0.0;
}
inline bool operator!=(const SurfaceDesc& a, const SurfaceDesc& b) { return !(a == b); }
// 「どれか 1 つでもシーン設定と違う値を持つか」= 専用の接触材質が要るか。
inline bool surfaceIsCustom(const SurfaceDesc& s) {
    return s.friction >= 0.0f || s.restitution >= 0.0f || s.rolling >= 0.0f ||
           s.cohesion != 0.0f || s.young >= 0.0f || s.poisson >= 0.0f;
}

// 衝突レイヤ。ボディは 0〜7 のレイヤに属し（既定 0 = 地面もここ）、
// nocollide に挙げたレイヤの物とは当たらない（Chrono の衝突ファミリ 0〜7。
// 8〜15 はソフトボディの粒子が使う）。同士討ちしない群れ、素通りする
// 飾りなどに。Bullet は片側が拒めば当たらないので、片方に書けば足りる。
constexpr int kCollisionLayers = 8;

// 車輪の剛体に付けるソフトタイヤ（<body> の中の <softtire>。components/SoftTireComponent）。
// 車両のソフトタイヤ（vehicle/SoftTire）を、レイキャスト式の車両ではない「車輪の剛体」
// （ジョイントで組んだ車の wheel_fl など）に付ける。見た目だけの物（物理へ力を返さない）で、
// ボディの姿勢（車輪の中心と車軸）と路面からタイヤの変形メッシュを解いて描く。
//   tire     … 形と硬さ（TireDesc の radius width rimRadius rimWidth segments rows
//              sidewallRows stiffness damping pressure grip iterations）
//   position … 車輪の中心（ボディのローカル）、axis … 車軸（ボディのローカル）
//   force    … 路面がタイヤに掛けている力（ワールド、N）を読む制御器の変数の頭
//              （var:<force>.x / .y / .z）。接地面がリムに対して 横の力 ÷ lateral、前後の力 ÷
//              longitudinal だけずれる（実物のタイヤの横・前後の剛性 N/m）。空 = 食いつき
//              （grip）で接地面のずれを自分で出す
struct SoftTireDesc {
    wizengine::vehicle::TireDesc tire = defaultTire();
    Vec3d position{0.0, 0.0, 0.0};
    Vec3d axis{1.0, 0.0, 0.0};
    std::string force;
    double lateral = 160000.0;        // N/m
    double longitudinal = 320000.0;   // N/m
    Color3 color{0.02f, 0.02f, 0.022f};
    MaterialDesc material = defaultMaterial();

    static wizengine::vehicle::TireDesc defaultTire() {
        wizengine::vehicle::TireDesc t;
        t.soft = true;
        t.radius = 0.33;
        t.width = 0.225;
        t.rimRadius = 0.2159;   // 17 インチ
        t.rimWidth = 0.0;
        t.segments = 56;
        t.rows = 7;
        t.sidewallRows = 4;
        t.stiffness = 150000.0;
        t.damping = 0.3;
        t.pressure = 341325.0;  // 240 kPa（ゲージ）
        t.grip = 1.2;
        t.iterations = 4;
        return t;
    }
    static MaterialDesc defaultMaterial() {
        MaterialDesc m;
        m.roughness = 0.85;
        m.reflectance = 0.4;
        return m;
    }
};

// 解く側（SoftTire）の作り直しが要る違いか（色・材質だけなら作り直さない）。
inline bool sameSoftTirePhysics(const SoftTireDesc& a, const SoftTireDesc& b) {
    const auto& x = a.tire;
    const auto& y = b.tire;
    return x.radius == y.radius && x.width == y.width && x.rimRadius == y.rimRadius &&
           x.rimWidth == y.rimWidth && x.segments == y.segments && x.rows == y.rows &&
           x.sidewallRows == y.sidewallRows && x.stiffness == y.stiffness &&
           x.damping == y.damping && x.pressure == y.pressure && x.grip == y.grip &&
           x.iterations == y.iterations && a.position.x == b.position.x &&
           a.position.y == b.position.y && a.position.z == b.position.z &&
           a.axis.x == b.axis.x && a.axis.y == b.axis.y && a.axis.z == b.axis.z &&
           a.force == b.force && a.lateral == b.lateral && a.longitudinal == b.longitudinal;
}

// 接触物性・描画とは独立した、接続断面の簡易強度評価。
struct StrengthDesc {
    std::string grade;
    std::string load = "axial";
    double yieldMPa = 0;
    double areaMM2 = 0;
    double modulusMM3 = 0;  // 曲げは Z、ねじりは Zp

    bool valid() const {
        const bool axial = load == "axial" || load == "axialBending" || load == "axialTorsion";
        return !grade.empty() && grade.size() <= 64 &&
               grade.find_first_of("<>&\"'\r\n\t") == std::string::npos &&
               (axial || load == "bending" || load == "torsion") &&
               yieldMPa > 0 && yieldMPa <= 1e6 &&
               areaMM2 >= (axial ? 1e-6 : 0) && areaMM2 <= 1e12 &&
               modulusMM3 >= (load == "axial" ? 0 : 1e-6) && modulusMM3 <= 1e18;
    }

    // 反力は絶対値のみ。軸力と曲げの併用時は最大絶対値となる縁を評価する。
    double equivalentMPa(double force, double torque) const {
        const double normal = (load == "torsion" || load == "bending") ? 0 : std::abs(force) / areaMM2;
        if (load == "axial") return normal;
        const double momentStress = std::abs(torque) * 1000 / modulusMM3;
        if (load == "torsion" || load == "axialTorsion")
            return std::hypot(normal, std::sqrt(3.0) * momentStress);
        return normal + momentStress;
    }
};

struct BodyDesc {
    StrengthDesc strength;
    std::string name;
    ShapeKind shape = ShapeKind::Box;
    // shape=Model のとき、どの glTF モデルで描くか（シーン文書の <asset> 節に
    // ある <mesh> の名前）。空や未知の名前は球へフォールバックする。
    std::string mesh;
    // 当たり判定の形。ふつうは shape と同じだが、既存シーンのように
    //「見た目は glTF モデル・当たりは球」という組み合わせがあるので分けて
    // 持つ。collision=Model は「モデルの凸包」の意味で、読めなければ球。
    ShapeKind collision = ShapeKind::Box;
    // true = collision=Model のとき、モデルの凸包 1 つではなく glTF の三角形の
    // まとまり（プリミティブ）ごとの凸包を部品にした 1 つのボディ（凸分解した形。
    // 文書の <geom type="mesh" parts="true">。物理プラグインの約束 v21）。
    // 質量 mass を部品の体積で分け、重心・慣性は部品の和から決める。
    bool hullParts = false;
    // Box は各辺の長さ、Sphere と Model は size.x を直径として使う。
    Vec3d size{0.5, 0.5, 0.5};
    Vec3d position{0.0, 1.0, 0.0};
    Vec3d rotation{0.0, 0.0, 0.0};  // オイラー角（度, X→Y→Z の順）
    double mass = 1.0;              // kg。密度は体積から逆算する
    bool fixed = false;             // true = 動かない土台
    // true = キネマティック（力・重力・接触では動かず、速度 velocity / angvel と制御器の
    // body:<名前>.vx.. で進む。他の物は押す。物理プラグインの約束 v14）。fixed より勝つ。
    bool kinematic = false;
    // 触れたら動かす（物理プラグインの約束 v43）: "<名前>:<名前>"。kinematic のときだけ効く。2 つの組の
    // 接触が初めて見つかった刻みの解く前に動く物へ戻す（同じ文字のジョイントの release と同じ決まり）。
    // 開始・Reset でキネマティックに戻る。空 = 使わない。文書は <body kinematic="true" release="ball:t">。
    std::string release;
    // false = 休ませて始める（動かず何とも当たらない。制御器の body:<名前>.enabled で戻す。
    // 物理プラグインの約束 v22）。開始・Reset でこの値に戻る。
    bool enabled = true;
    // false = シミュレート中にマウス・タッチ・XR の手で掴めない（クリック / タッチ / 手のレイは
    // この物で止まる = 後ろの物も掴まない）。部屋・建物のような、揺らす・動かすけれど人が
    // 掴んで引っぱる物ではないもの向け。エディタでの選択・配置には効かない。
    bool grabbable = true;
    Color3 color;
    // 材質（PBR）。色と違って「どう光るか」だけを決める。
    MaterialDesc material;
    // このオブジェクトに付いているイベントアセットの名前（文書では
    // <body> の中の <event name="..."/>）。順番はインスペクタの並び順で、
    // 同じ名前は 1 回だけ。番号ではなく名前で持つので、保存でオブジェクトを
    // 詰めても付け替えが要らない。
    std::vector<std::string> events;
    // 車輪の部品（<body> の中の <wheel> <antiroll> <steering> <powertrain>）。hasVehicle =
    // 車輪が 1 本以上（clampBody が揃える）。hasVehicle のオブジェクトは
    // シミュレート中に VehicleComponent が「車体」として扱い、サスと
    // タイヤの力を掛ける。設計値は src/vehicle/VehicleTypes.h。
    bool hasVehicle = false;
    wizengine::vehicle::VehicleDesc vehicle;
    // 付いているプレハブ（<asset> の <prefab> の名前）。空 = 無し（車両なら
    // 組み込みのクルマの見た目、それ以外は形状そのもの）。
    std::string prefab;
    // ソフトボディ（<body> の中の <soft> 節）。hasSoft なら剛体ではなく
    // 粒子の格子として作られる（上の SoftDesc）。形と大きさ（size）は
    // 格子の外形、mass は全粒子の合計。
    bool hasSoft = false;
    SoftDesc soft;
    // ノード＆ビーム構造（<body> の中の <nodebeam name/>。<asset> の <nodebeam> を名前で
    // 参照する。空 = 無し）。付いたオブジェクトは geom を持たない固定のフレーム（代理）に
    // なり、網そのものはシミュレート中に NodeBeamComponent の独自ソルバが動かす（代理の
    // 姿勢は毎ステップ網の構造のノードに当てはめた姿勢へ置き直す = カメラの追従・
    // 制御器のセンサ・選択がそのまま効く）。設計値は nodebeam/NodeBeamTypes.h。
    // flexbody の tint の材質は color と material で塗る。
    std::string nodebeam;
    // 車輪の剛体のソフトタイヤ（<body> の中の <softtire>、上の SoftTireDesc）。見た目だけ。
    bool hasSoftTire = false;
    SoftTireDesc softTire;
    // 接触の物性（摩擦・反発・転がり・粘着）。既定はシーン設定に従う。
    SurfaceDesc surface;
    // 衝突レイヤ（0〜7）と、当たらないレイヤの一覧（文書では nocollide="1 3"）。
    int layer = 0;
    std::vector<int> nocollide;
    // 重力を受けるか（false = 無重力。Chrono の SetUseGravity / SetNoGravity）。
    bool gravity = true;
    // 初速。シミュレート開始（と Reset）で置いた姿勢に戻すときに与える。
    // 速度は m/s、角速度は deg/s（ワールド軸まわり）。
    Vec3d velocity{0.0, 0.0, 0.0};
    Vec3d angularVelocity{0.0, 0.0, 0.0};
    // 定常荷重（ワールド座標。力 N は重心へ、トルク N·m はそのまま）。
    // 風・推力・浮力の代わり。Chrono の ChLoadBodyForce / ChLoadBodyTorque
    // （荷重コンテナ）なので Core バックエンド専用 - Multicore で使うと
    // Scene が Core へ自動で切り替える。0 = 無し。
    Vec3d force{0.0, 0.0, 0.0};
    Vec3d torque{0.0, 0.0, 0.0};
    // 質量の分布（物理プラグインへ渡す。文書では inertia="ixx iyy izz" com="x y z"）。
    // inertia はボディの軸の主慣性モーメント（kg m^2）。0 以下の成分 = 形と質量から自動。
    // com は重心のずらし（ボディのローカル、m）。ボディの原点（pos・読み出す姿勢）は
    // 動かさず、重さの中心だけを動かす。組み込みの物理は慣性だけ効かせ、com は警告して無視。
    Vec3d inertia{0.0, 0.0, 0.0};
    Vec3d com{0.0, 0.0, 0.0};

    // 形状から体積を出す。箱・球は密度 = mass / volume を Chrono に渡すので、
    // 形や大きさを変えても質量は指定どおりに保たれる。見た目ではなく
    // **当たり判定の形**で計算する（質量は物理側の量なので）。凸包
    // （collision=Model）は密度を使わず mass をそのまま渡す（凸包の体積は
    // モデルの大きさ次第で size と無関係 = 密度から出すと桁違いになる）。
    // ここの値は凸包が読めず球へ倒れたときの見積もりにだけ効く。
    double volume() const {
        if (collision == ShapeKind::Sphere) {
            const double r = size.x * 0.5;
            return (4.0 / 3.0) * kPi * r * r * r;
        }
        // 下限は 10 µm 角（1e-15 m^3）。半径 0.15 mm の粒（1.4e-11 m^3）も密度 = mass / volume で渡す
        // （以前は 1e-9 = 1 mm 角で、それより小さい物は密度 1000 に倒れて質量が指定と変わった）。
        const double v = size.x * size.y * size.z;
        return v > 1e-15 ? v : 1e-15;
    }
    double density() const {
        const double v = volume();
        return (mass > 0.0 && v > 1e-15) ? mass / v : 1000.0;
    }
    // 選択判定・描画で使う代表半径（Sphere/Model）と半サイズ（Box）。
    double radius() const { return size.x * 0.5; }
};

// 部品の socket "wheel:<名前>"（以前の "wheel:<軸>:<L|R>" も）が指すこの物の車輪の番号。
// 車輪のソケットでない・その名前の車輪が無ければ -1。
inline int wheelSocketIndex(const BodyDesc& b, const std::string& socket) {
    std::string name;
    if (!b.hasVehicle || !parseWheelSocket(socket, name)) return -1;
    return b.vehicle.wheelIndex(name);
}

// 2つの剛体（または剛体と地面）をつなぐ拘束。anchor / axis はワールド座標で
// 持つ: エディタ上で「ここを軸に回す」と指定した位置と向きそのもの。
// bodyA / bodyB は オブジェクト番号。-1 は「地面（ワールド）」。
struct JointDesc {
    std::string name;
    JointKind kind = JointKind::Revolute;
    int bodyA = -1;
    int bodyB = -1;
    Vec3d anchor{0.0, 1.0, 0.0};
    Vec3d axis{0.0, 1.0, 0.0};
    // Distance: 保つ距離。Spring: 自然長。0 = 現在の間隔をそのまま使う。
    double distance = 0.0;
    // 可動範囲（文書では range="lo hi"。書けば limited）。Revolute /
    // Cylindrical / Universal は角度 (deg)、Prismatic は距離 (m)。他の種類と
    // モータ付きでは無視（作るときに警告）。
    bool limited = false;
    double limitLo = -45.0;
    double limitHi = 45.0;
    // 駆動（Revolute / Prismatic のみ。上の MotorMode）。target の単位は
    // モードと種類で決まる: 角速度 deg/s・角度 deg・トルク N·m、または
    // 速度 m/s・位置 m・力 N。実行中はイベントの setMotor で書き換えられる。
    MotorMode motor = MotorMode::None;
    double motorTarget = 0.0;
    // Universal の 2 本目の十字軸の目標（文書では target="1 本目 2 本目"。単位は motorTarget と同じ）。
    double motorTarget2 = 0.0;
    // モータが出せる力の大きさの上限（文書では maxforce。speed / position モータ）。
    // 回転は N·m、直動は N。負 = 上限なし、0 = 力を出さない（自由に動く）。
    double motorMaxForce = -1.0;
    // モータの柔らかさ（文書では motorcompliance。speed / position モータ）。目標からのずれ / 力
    // （speed は m/s / N・rad/s / N·m、position は m / N・rad / N·m）。負 = エンジンの既定。
    double motorCompliance = -1.0;
    // ジョイントの解き方の希望（文書では solve="direct|iterative|both"）。0 = エンジン任せ、
    // 1 = 直接法、2 = 反復法、3 = 両方。組み込みの物理は使わない（外部の物理プラグインへ渡すだけ）。
    int solve = 0;
    // 戻したときに今の姿勢でつなぎ直す（文書では capture="true"、約束 v44）。enabled="false" で始めて
    // 制御器の joint:<名前>.enabled で戻すと、その時の 2 体の相対の姿勢を保つ（触れたらつかむ吸着など）。
    // 組み込みの物理には無く、1 度警告して張ったときの姿勢で戻す。
    bool capture = false;
    // ばね・ダンパ。Spring 種類では 2 点間のばね（k N/m, c N·s/m）。Revolute に
    // 書けば回転ばね（k N·m/rad, c N·m·s/rad、自然角 = 開始姿勢）、Prismatic
    // に書けば軸方向のばね（両体の中心間、自然長 = 開始時の距離）。0 = 無し。
    double stiffness = 0.0;
    double damping = 0.0;
    // 破断: 拘束の反力（力の大きさ、N）がこれを超えたステップで外れる。
    // 0 = 切れない。外れると onJointBreak トリガーが発火する。
    double breakForce = 0.0;
    // 破断の判定から軸（axis）方向の力を除く: 反力のうち軸に垂直な成分の大きさを
    // breakForce と比べる（ヒンジが軸の向きに重さを支えたまま、横へ引きはがす力で
    // 切れる）。false = 反力の大きさ全体。文書は breakmode="lateral"。
    bool breakLateral = false;
    // 開始時に外しておく（false）。制御器の joint:<名前>.enabled で戻せる（物理プラグインの約束 v25）。
    // 開始・Reset でこの値に戻る。文書は <joint enabled="false">。
    bool enabled = true;
    // 触れたら外す（物理プラグインの約束 v42）: "<名前>:<名前>"。2 つの組（オブジェクトの name・
    // その名前が無ければ名前がその文字で始まる物の全部）の接触が初めて見つかった刻みに、解く前に
    // このジョイントを外す（1 回だけ。同じ文字のジョイントはまとめて外す）。空 = 使わない。
    // 文書は <joint release="ball:t">。
    std::string release;
    // Gear: 変速比（シャフト 2 の角速度 / シャフト 1 の角速度）。Screw:
    // 1 回転あたりの前進 (m)。
    double ratio = 1.0;
    double pitch = 0.01;
    // Gear: シャフト 2 の歯車が内歯車（シャフト 1 の歯車がその内側でかみ合う。
    // 遊星歯車のプラネット ⇄ リングギヤ）。false = 外歯車どうし（逆向きに回る）。
    // ratio は大きさだけが効く（向きはこれで決まる）。
    bool epicyclic = false;
    // Gear の 2 本目のシャフト（ワールド座標）。axis2 が零ベクトルなら axis と
    // 同じ向き、anchor2 が零ベクトルなら B の中心を使う。
    Vec3d anchor2{0.0, 0.0, 0.0};
    Vec3d axis2{0.0, 0.0, 0.0};
    // Bushing: 回転 3 軸の剛性 (N·m/rad) と減衰 (N·m·s/rad)。並進は
    // stiffness / damping（N/m, N·s/m）を 3 軸に同じ値で使う。
    double rotStiffness = 0.0;
    double rotDamping = 0.0;
    // 拘束の柔らかさ（文書では compliance="並進 回転" と compliancedamping）。
    // 止めている並進 (m/N)・回転 (rad/(N·m)) の譲りやすさと、その減衰の時定数 (s)。
    // 負 = バックエンドの既定のまま（書かない）。0 = できるだけ固く。
    double linCompliance = -1.0;
    double rotCompliance = -1.0;
    // 軸の向きだけの柔らかさ（文書では axiscompliance="並進 回転"）。軸に沿った並進と軸まわりの
    // 回転に、上の値の代わりに掛ける。負 = 上の値と同じ。
    double linComplianceAxial = -1.0;
    double rotComplianceAxial = -1.0;
    double complianceDamping = -1.0;
    // 拘束の遊び（文書では slack="並進 回転"）。止めている並進 (m)・回転 (度) を、張った
    // 姿勢から ±この量まで自由に動かす。負 = 遊びなし。
    double linSlack = -1.0;
    double rotSlack = -1.0;
    // 球ジョイントのコーン制限（文書では cone="半角 1 半角 2"、度）。1 = フレームの X へ倒れる向き、
    // 2 = Y へ倒れる向き（フレーム = Z を axis へ最短で回したもの）。負 = 無し。ball の range は
    // axis まわりのねじれの幅（度）。
    double coneAngle1 = -1.0;
    double coneAngle2 = -1.0;
    // ジョイントの摩擦の係数（文書では friction= / conefriction=）。自由な向きの摩擦の上限 =
    // friction x |反力|（回転は m を含めたトルクの上限）。conefriction は球ジョイントのコーンの縁の
    // 摩擦。負 = 無し。
    double friction = -1.0;
    double coneFriction = -1.0;
    // Spline の点列（文書では points="x y z x y z ..."、ワールド座標 m、2 点以上）・補間の張り
    // （tension、0..1。0 = Catmull-Rom）・接線まわりの回転を止めるか（twist="lock"）。
    std::vector<Vec3d> points;
    double tension = 0.0;
    bool twistLocked = false;
    // Rope の点の持ち主（points と同じ数。文書では via="world body1 body2 .."、0 = 世界・1 = body1・
    // 2 = body2）。点列は上の points を使う。
    std::vector<int> via;
};

// ジョイントの値を常識的な範囲へ。リミットは lo <= hi に並べ替える。有限でない値
// （NaN と ±∞）は既定値（JointDesc の初期値）。
inline JointDesc clampJoint(JointDesc j) {
    const JointDesc d;
    const auto cl = clampOrFallback;
    // 並べ替えは丸めの後（有限でない値を既定値にしてから比べる。有限の値では
    // 丸めが単調なので、先に並べ替えるのと結果は同じ）。
    j.limitLo = cl(j.limitLo, -100000.0, 100000.0, d.limitLo);
    j.limitHi = cl(j.limitHi, -100000.0, 100000.0, d.limitHi);
    if (j.limitLo > j.limitHi) std::swap(j.limitLo, j.limitHi);
    j.motorTarget = cl(j.motorTarget, -1000000.0, 1000000.0, d.motorTarget);
    j.motorTarget2 = cl(j.motorTarget2, -1000000.0, 1000000.0, d.motorTarget2);
    j.motorMaxForce = cl(j.motorMaxForce, -1.0, 1.0e12, d.motorMaxForce);
    if (j.motorMaxForce < 0.0) j.motorMaxForce = -1.0;
    j.stiffness = cl(j.stiffness, 0.0, 1.0e9, d.stiffness);
    j.damping = cl(j.damping, 0.0, 1.0e9, d.damping);
    j.breakForce = cl(j.breakForce, 0.0, 1.0e9, d.breakForce);
    j.rotStiffness = cl(j.rotStiffness, 0.0, 1.0e9, d.rotStiffness);
    j.rotDamping = cl(j.rotDamping, 0.0, 1.0e9, d.rotDamping);
    // 柔らかさは負なら「既定」にそろえる（-1）。柔らかさの上限は 1（1 N で 1 m / 1 rad）。
    // 減衰は時定数（秒）なので別の上限（1000 s）。以前は柔らかさと同じ 1 で切っていて、
    // 減衰比 1.5 の時定数 1.34 s が黙って 1 s になっていた。
    auto soft = [&](double v, double def, double hi) {
        v = cl(v, -1.0, hi, def);
        return v < 0.0 ? -1.0 : v;
    };
    j.linCompliance = soft(j.linCompliance, d.linCompliance, 1.0);
    j.rotCompliance = soft(j.rotCompliance, d.rotCompliance, 1.0);
    j.linComplianceAxial = soft(j.linComplianceAxial, d.linComplianceAxial, 1.0);
    j.rotComplianceAxial = soft(j.rotComplianceAxial, d.rotComplianceAxial, 1.0);
    j.complianceDamping = soft(j.complianceDamping, d.complianceDamping, 1000.0);
    j.motorCompliance = soft(j.motorCompliance, d.motorCompliance, 1.0);
    if (j.solve < 0 || j.solve > 3) j.solve = 0;
    j.linSlack = cl(j.linSlack, -1.0, 1000.0, d.linSlack);
    if (j.linSlack < 0.0) j.linSlack = -1.0;
    j.rotSlack = cl(j.rotSlack, -1.0, 180.0, d.rotSlack);
    if (j.rotSlack < 0.0) j.rotSlack = -1.0;
    // コーンの半角は 0 < 角 < 90 度（0 以下は無し）。片方だけ正なら円のコーン。
    j.coneAngle1 = cl(j.coneAngle1, -1.0, 89.9, d.coneAngle1);
    j.coneAngle2 = cl(j.coneAngle2, -1.0, 89.9, d.coneAngle2);
    if (j.coneAngle1 <= 0.0) j.coneAngle1 = -1.0;
    if (j.coneAngle2 <= 0.0) j.coneAngle2 = -1.0;
    if (j.coneAngle1 < 0.0 && j.coneAngle2 > 0.0) j.coneAngle1 = j.coneAngle2;
    if (j.coneAngle2 < 0.0 && j.coneAngle1 > 0.0) j.coneAngle2 = j.coneAngle1;
    // 摩擦の係数は 0 < 係数 <= 100（0 以下は無し）。
    j.friction = cl(j.friction, -1.0, 100.0, d.friction);
    j.coneFriction = cl(j.coneFriction, -1.0, 100.0, d.coneFriction);
    if (j.friction <= 0.0) j.friction = -1.0;
    if (j.coneFriction <= 0.0) j.coneFriction = -1.0;
    if (j.ratio == 0.0) j.ratio = d.ratio;
    j.ratio = cl(j.ratio, -1000.0, 1000.0, d.ratio);
    j.pitch = cl(j.pitch, -10.0, 10.0, d.pitch);
    if (j.pitch == 0.0) j.pitch = d.pitch;
    j.distance = cl(j.distance, 0.0, 1000.0, d.distance);
    if (j.kind != JointKind::Gear) j.epicyclic = false;
    // Spline / Rope の点は有限な値だけ残す（Rope の持ち主も同じ点を残す。足りなければ世界、
    // 0..2 の外も世界）。張りは 0..1。
    {
        std::vector<Vec3d> keep;
        std::vector<int> keepVia;
        for (std::size_t i = 0; i < j.points.size(); ++i) {
            const auto& p = j.points[i];
            if (std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
                keep.push_back(p);
                const int o = i < j.via.size() ? j.via[i] : 0;
                keepVia.push_back(o >= 0 && o <= 2 ? o : 0);
            }
        }
        j.points.swap(keep);
        if (j.kind == JointKind::Rope) j.via.swap(keepVia);
        else j.via.clear();
    }
    j.tension = cl(j.tension, 0.0, 1.0, d.tension);
    // モータは回転 / 直動と、自在継手の十字軸（speed / position）・曲線とねじ（speed、ねじは約束 v54）にしか付かない。
    if (j.kind == JointKind::Universal) {
        if (j.motor == MotorMode::Force) j.motor = MotorMode::None;
    } else if (j.kind == JointKind::Spline || j.kind == JointKind::Screw) {
        if (j.motor != MotorMode::Speed) j.motor = MotorMode::None;
    } else if (j.kind != JointKind::Revolute && j.kind != JointKind::Prismatic) {
        j.motor = MotorMode::None;
    }
    return j;
}

// ---- ライト -----------------------------------------------------------------
// Sun は平行光（位置は届く光に影響せず、アイコンの置き場でしかない）、Point は
// 全方向、Spot は向いた先への円錐。向きは rotation（オイラー角・度）で持ち、
// 実際の方向ベクトルは「回転ゼロ = 真下 (0,-1,0)」を回したもの
// （scenemath::lightDirection）。kind / shadows / falloff / 円錐角は Filament の
// ライト実体を決めるので、変更は実体の作り直し（rebuild）として扱う。
enum class LightKind { Sun, Point, Spot };

inline const char* lightKindName(LightKind k) {
    switch (k) {
        case LightKind::Sun: return "sun";
        case LightKind::Spot: return "spot";
        case LightKind::Point: break;
    }
    return "point";
}
inline LightKind lightKindFromName(const std::string& s, LightKind fallback) {
    if (s == "sun" || s == "directional") return LightKind::Sun;
    if (s == "point") return LightKind::Point;
    if (s == "spot") return LightKind::Spot;
    return fallback;
}

// 1 灯の設計値。intensity の単位は Sun がルクス（太陽 ~10万）、Point / Spot が
// ルーメン（60W 電球 ~800 lm。太陽下のシーンでは驚くほど大きな値が要る）。
struct LightDesc {
    std::string name;
    LightKind kind = LightKind::Point;
    Vec3d position{0.0, 3.0, 0.0};
    Vec3d rotation{0.0, 0.0, 0.0};  // オイラー角（度）。ゼロ = 真下を向く
    Color3 color{1.0f, 1.0f, 1.0f};
    double intensity = 300000.0;
    double falloff = 25.0;          // Point/Spot の届く距離 (m)
    double spotInnerDeg = 25.0;     // Spot: 全力の円錐（半頂角・度）
    double spotOuterDeg = 35.0;     // Spot: 減衰しきる円錐（半頂角・度）
    bool shadows = false;
};

// ---- 地面と環境光 -----------------------------------------------------------
// どちらもシーンの一部（文書の <worldbody> の <ground/> と <environment/>）。
// 節を書かない文書はこの既定値で開く（ライト・カメラと同じ扱い）。

// 地面とテレインの層が共通で使う、テクスチャのタイル（1 リピートが覆う m）の
// 範囲。地面は clampGround、テレインの層は Scene の sanitizeTerrainLayers が使う。
constexpr double kSurfaceTileMin = 0.1;
constexpr double kSurfaceTileMax = 100.0;

// 地面。物理の床（当たり判定の箱）と見える地面（テクスチャ付きの板）は
// 半分の広さを別々に持つ - 作業の目安になる床は見えている範囲より広く
// 効いていてほしいため。texture は assets/ からの相対パス（空 = 市松模様）。
struct GroundDesc {
    // 地面はシーンの 1 オブジェクト（階層一覧に出て、選ぶと Inspector に
    // 欄が出る）。false = 削除済み: 見える地面も物理の床（当たり判定）も
    // 無く、車輪のレイも y = 0 の平面に当てない。ジョイントの「ワールド側」の
    // 受けは当たり判定の無い固定フレームとして残る（番号は変わらない）。
    bool enabled = true;
    // 置き場所（Inspector の Transform とギズモで動かす）。position は床の面の
    // 中心（既定 = 原点 = 従来の y = 0 の床）、rotation はオイラー角（度、
    // SceneMath と同じ R = Rz*Ry*Rx）。回転すると斜面の床になる。size / visual
    // はこのローカルの X / Z の半寸法。
    Vec3d position{0.0, 0.0, 0.0};
    Vec3d rotation{0.0, 0.0, 0.0};
    double half = 10.0;        // 物理の床の半分の広さ (m)。MuJoCo と同じ半寸法
    double visualHalf = 8.0;   // 見える地面の半分の広さ (m)
    std::string texture = "textures/ground.png";
    double tile = 2.0;         // テクスチャ 1 リピートが覆うメートル
    Color3 tint{1.0f, 1.0f, 1.0f};  // テクスチャに乗す色（白 = 画像のまま）
    // 地面の材質。既定は従来どおりのつや消し。濡れたアスファルトなら
    // roughness 0.2 前後にすると、環境と物が映り込む（SSR と相性が良い）。
    double roughness = 0.9;
    double metallic = 0.0;
};

// 環境光（IBL）。assets/ の Radiance .hdr を GPU 上でキューブマップ化して
// 使う。空 = 環境マップ無し（一様な弱いアンビエントのみ）。
struct EnvironmentDesc {
    std::string hdr = "studio.hdr";
    double intensity = 30000.0;
    // 背景としても出すか。false = 従来どおり無地の背景（HDR は光としてだけ
    // 使う）。true にすると、映り込んでいる環境がそのまま背景に見える
    // ＝ 写真らしさがいちばん安く上がるスイッチ。
    bool skybox = false;
    // 背景だけ別のパノラマにする（assets/ 相対の .hdr。空 = hdr をそのまま背景に出す）。
    // 室内のシーン向け: 光と映り込みは室内の環境マップ、窓の外に見えるのは空、と分ける
    // （屋外の空をそのまま光に使うと、壁に遮られずに部屋の中まで空の色で照らしてしまう）。
    // skybox = true のときだけ使う。
    std::string sky;
    // 背景の明るさ（intensity と同じ単位）。0 = intensity と同じ。
    double skyIntensity = 0.0;
};

// ---- テレイン（シーン文書の <worldbody> の <terrain/>）-----------------------
// 起伏のある地面。シーンに 1 つで、節を書かない文書は
// テレイン無し（SceneDocument::hasTerrain = false）。高さ格子そのものは
// 文書に持たず、1 ファイル
// assets/terrains/<data>.terrain（src/terrain/TerrainFile）が持つ。文書が
// 持つのはそのファイルの名前（data）と背番号（guid）・置き場所・表面だけ。
// このヘッダは src/terrain を include しない（文書の型は Chrono / Filament /
// 実装のどれにも依存しない）。
//
// **size は全幅**（1 辺の長さ）。<ground size> の半寸法（MuJoCo 流）とは
// 違うので注意 - テレインは 1 辺の長さで数える。pos は X / Z が中心、**Y が最低点**（起伏は pos.y から
// pos.y + height の間に収まる）。
// 整数の属性の上限（JSON・XML の読み込みと clampTerrain が共通で使う）。
constexpr int kTerrainMaxResolution = 1024;
// 高さの上限の下限 (m)。0 にすると起伏が潰れて戻らず（比例伸縮の倍率が無限大）、
// .terrain にも書けない（TerrainFile は正の高さだけを受ける）ので、0 より上に保つ。
constexpr double kTerrainMinHeight = 0.1;
constexpr int kTerrainMaxOctaves = 16;
struct TerrainDesc {
    // テレイン名（assets/terrains/<data>.terrain）と背番号（32 桁の小文字 hex、
    // 空 = 無し）。どちらも XML の属性で、ブラウザの部分更新（terrainFromJson）
    // では変えない（名前の変更・開くは専用の口）。
    std::string data;
    std::string guid;
    Vec3d position{0.0, 0.0, 0.0};  // X / Z = 中心、Y = 最低点 (m)
    // 回転（オイラー角・度、R = Rz*Ry*Rx）。回転の中心は position。高さ格子は
    // 原点基準（中心 0・最低点 0）のまま持ち、この位置と回転を「テレインの
    // フレーム」として接触・レイ・描画の境界で掛ける（動かしても格子は
    // 作り直さない）。
    Vec3d rotation{0.0, 0.0, 0.0};
    // **実行時だけの値**（XML には書かない = .terrain ファイルだけが持つ）。
    // JSON（/scene と edit.terrain）とブラウザの欄のために持つ。
    double size = 200.0;          // 1 辺の長さ (m)。全幅（半寸法ではない）
    int resolution = 256;         // 1 辺のセル（クアッド）数（1〜1024）
    double height = 20.0;         // 高さの上限 (m)。起伏は 0〜height
    // 表面。塗り分けの層（テクスチャ・法線・マスク・タイル・粗さ・金属・法線の
    // 強さ）は .terrain ファイルが持つのでここには無い（Scene の terrainLayers_）。
    // 色は全層に共通。粗さ・金属は層ごとに持ち、層の値が空（全体に従う）の層は
    // ここの値を使う（マスクのある層はマスクが勝つ）。
    Color3 color{0.35f, 0.45f, 0.25f};  // 単色 / テクスチャに乗す色（リニア）
    double roughness = 0.9;       // 地面と同じつや消しが既定
    double metallic = 0.0;
    // 掘れる地面（物理プラグインの約束 v34）。deform = true のとき、掘れる地面を持つ物理なら
    // 地面の当たりと形の変化を物理に任せ、変わった高さを描画へ戻す。持たない物理（Core）は
    // 今までどおり動かない地面（1 度警告）。XML の <terrain deform depth soil> と子の <digger>。
    struct Digger {
        std::string body;                 // 掘る道具にするボディの名前
        Vec3d cutA, cutB, topA, topB;     // 刃先・受ける面の上の縁（ボディの座標）
        Vec3d direction;                  // 刃が土に入る向き（ボディの座標。零 = 物理任せ）
        std::string options;              // 物理固有の設定（"名前=値" の空白区切り）
    };
    bool deform = false;
    double depth = 0.0;                   // 掘れる深さ (m)。0 以下 = 物理の既定
    std::string soil;                     // 土の種類の名前（物理が知っている名前。空 = 既定）
    std::vector<Digger> diggers;
};

// 1 次元のシャフト網（物理プラグインの約束 v35。XML の <shafts>）。回転の 1 自由度を持つ軸を
// 歯車でつなぎ、ヒンジ（type="hinge"）の相対回転へ結び、電気モータで回す。部品どうしは名前で
// 引く（軸は <shaft name>、ジョイントは <equality> の <joint name>）。持たない物理（Core）は
// 何もしない（1 度警告）。
struct ShaftsDesc {
    struct Shaft {
        std::string name;
        double inertia = 0.0;  // kg m²。0 以下 = 物理の既定
        double w0 = 0.0;       // 初めの角速度 (rad/s)
        double damping = 0.0;  // 角速度の減衰 (1/s)。dω/dt = −damping ω（約束 v36）
    };
    // 歯車: ω_b = ratio ω_a（負 = 逆回転）。
    // ratios="時刻 比 ..."（約束 v40、変速機）: その時刻から比を切り替える階段（時刻は増える順、網を張って
    // からの秒、最初の時刻より前は ratio）。空 = ratio の一定。
    struct Gear {
        std::string name;  // 任意。制御器の shaft:<name>.<量> で引く（約束 v52）
        std::string a, b;
        double ratio = 1.0;
        std::vector<double> ratioTime, ratioValue;
    };
    // 単純遊星（約束 v38）: ω_sun + k ω_ring − (1 + k) ω_carrier = 0。k = 1 は差動
    // （carrier = 入力、sun・ring = 左右の出力。入力 = 出力の平均、出力のトルクは等しい）。
    struct Planetary {
        std::string carrier, sun, ring;
        double k = 1.0;
    };
    // クラッチ（約束 v39）: 軸 a と b（空 = 固定のケース = ブレーキ）の角速度を合わせる 1 行。
    // 伝えるトルクの上限 |τ| ≤ torque(t)。viscosity の表があれば τ = viscosity(t) (ω_a − ω_b) の
    // 柔らかい行（0 = 伝えない = 切れている）。どちらも「時刻 値 時刻 値 ...」の折れ線（端の外は端の
    // 値）、空 = 上限なし / 固い。時刻は網を張ってからの秒（開始時に張るのでふつうは simTime）。
    struct Clutch {
        std::string name;  // 任意。制御器の shaft:<name>.<量> で引く（約束 v52）
        std::string a, b;
        std::vector<double> torqueTime, torque;
        std::vector<double> viscosityTime, viscosity;
    };
    // 軸をヒンジの相対回転（body1 が body2 に対して軸まわりに回る角速度）に結ぶ。
    struct JointLink {
        std::string shaft, joint;
    };
    // 直流の電気モータ: L di/dt = V − R i − Ke ω、軸へのトルク Kt i（反トルクは固定のケースへ）。
    struct ElectricMotor {
        std::string shaft;
        double voltage = 0.0, resistance = 1.0, inductance = 0.0;
        double torqueConstant = 1.0, emfConstant = 1.0;
    };
    // 燃焼エンジン（約束 v51）: 平均値エンジンモデル（吸気の圧力の微分方程式）で軸 shaft を回す。
    // 式と内部の係数の決め方は PhysicsPlugin.h の ShaftCombustionEngineDesc。throttle は「時刻 値 ...」の折れ線。
    struct CombustionEngine {
        std::string name;  // 任意。制御器の shaft:<name>.<量> で引く（約束 v52）
        std::string shaft;
        double displacement = 0.0;                    // 排気量 (m^3)
        double maxTorque = 0.0, maxTorqueRpm = 0.0;   // 全開で maxTorqueRpm のときのトルク (N m)
        double idleRpm = 0.0;                         // スロットル 0・負荷なしで釣り合う回転数
        double maxRpm = 0.0;                          // 越えたら止まる（0 = 止めない）
        double cfr0 = 0.97, cfr1 = 0.15, cfr2 = 0.05; // 摩擦の平均有効圧 (bar) の係数
        double airFuel = 14.6, heatValue = 42.5e6;    // 空燃比・燃料の発熱量 (J/kg)
        double volumetric = 0.92, volumetricCurve = 0.9;  // 体積効率の最大と曲がり
        double idleAngle = 10.0, maxAngle = 90.0;     // 絞りの開き (度)
        double revolutions = 2.0;                     // 1 周期の回転数（4 ストローク = 2）
        std::vector<double> throttleTime, throttle;   // 時刻 (s) とスロットル 0〜1
    };
    // トルク表のエンジン（約束 v36）: 軸へのトルク = throttle × T(rpm)。T は回転数 (rpm) → トルク
    // (N m) の折れ線（端の外は端の値）、表が空なら torque。反トルクは固定のケースへ。
    struct Engine {
        std::string shaft;
        std::vector<double> rpm, torque;  // 表（同じ長さ、rpm は増える順）
        double defaultTorque = 0.0;       // 表が空のときのトルク (N m)
        double throttle = 1.0;            // 0〜1
        // 回転数の制御器（約束 v37）: targetRpm > 0 なら刻みごとに throttle を計算し直す。
        // 要るトルク (N m) = pGain e + dGain (e - 前の刻みの e) + iGain clamp(∫e dt, ±iRange)、
        // e = targetRpm - rpm。throttle = 要るトルク / T(rpm) を 0〜1 に制限する。
        double targetRpm = 0.0, pGain = 0.0, dGain = 0.0, iGain = 0.0, iRange = 0.0;
    };
    std::vector<Shaft> shafts;
    std::vector<Gear> gears;
    std::vector<Planetary> planetaries;
    std::vector<Clutch> clutches;  // v39
    // トルクコンバータ（約束 v47）: pump（入力）と turbine（出力）の 2 本の軸を流体でつなぐ。ν = ω_turbine /
    // ω_pump、ポンプへの反トルク geometry(ν) density diameter^5 ω_pump |ω_pump|、タービンへ efficiency(ν) 倍。
    // geometry= / efficiency= は「速度比 値 速度比 値 ...」（速度比は増える順、端の外は直線で延ばす）。
    struct TorqueConverter {
        std::string pump, turbine;
        std::vector<double> geometryRatio, geometry, efficiencyRatio, efficiency;
        double density = 890.0, diameter = 0.0;
    };
    std::vector<TorqueConverter> torqueConverters;  // v47
    // 油圧の網（約束 v48）: 節点（圧力を 1 つ持つ接合点。柔らかさ compliance m^3/Pa = 溜まる体積 / 圧力）、
    // パイプ（流量 m^3/s を持つ。流体の慣性 ρL/A と層流の抵抗 128 ρν L / (π d^4)）、軸で回すポンプ
    // （流量 = displacement ω、軸へ −displacement (P_to − P_from)）。端の名前 "tank" はタンク（圧力 tankPressure）。
    struct HydraulicNode {
        std::string name;
        double compliance = 1.0e-10;  // m^3/Pa
        double pressure = 0.0;        // 初めの圧力 (Pa)
    };
    struct Pipe {
        std::string name, from, to;
        double length = 1.0, diameter = 0.01;  // m
        double density = 800.0;                // kg/m^3
        double viscosity = 1.0e-5;             // 動粘度 m^2/s
        double flow = 0.0;                     // 初めの流量 (m^3/s、from → to が正)
        double maxFlow = 0.0;                  // v49: > 0 なら |Q| <= maxflow（定流量の弁）
        bool pumping = false;                  // v49: Q = maxflow に保つ（流れの源）
    };
    // v49: 直動ジョイント joint の 2 つの部屋を節点 in / out に結ぶシリンダ（伸びで in の部屋が areain v 増え、
    // out の部屋が areaout v 減る。力 P_in areain − P_out areaout）。
    struct Cylinder {
        std::string name, joint, in, out;
        double areaIn = 0.0, areaOut = 0.0;  // m^2
    };
    // v49: 節点 node から to（既定 tank）へ逃がすリリーフ弁（cracking で開き始め fullopen で drains 本すべて開く）。
    struct ReliefValve {
        std::string name, node, to = "tank";
        double cracking = 0.0, fullOpen = 0.0, area = 0.0;
        int drains = 6;
        double length = 0.1, density = 800.0, viscosity = 1.0e-5;
    };
    // v50: 口（節点 ports）の繋ぎ方を時刻で切り替えるスプール弁。段ごとに、つながる口の組の並び（仲間の無い口は閉じる）。
    struct SpoolValve {
        struct Stage {
            double time = 0.0;
            std::vector<std::vector<std::string>> links;
        };
        std::string name;
        std::vector<std::string> ports;
        std::vector<Stage> stages;
    };
    struct Pump {
        std::string name, shaft, from, to;
        double displacement = 0.0;  // m^3/rad
    };
    std::vector<HydraulicNode> hydraulicNodes;  // v48
    std::vector<Pipe> pipes;                    // v48
    std::vector<Pump> pumps;                    // v48
    std::vector<Cylinder> cylinders;            // v49
    std::vector<ReliefValve> reliefValves;      // v49
    std::vector<SpoolValve> spoolValves;        // v50
    double tankPressure = 0.0;                  // v48（Pa）
    std::vector<JointLink> jointLinks;
    std::vector<ElectricMotor> motors;
    std::vector<Engine> engines;
    std::vector<CombustionEngine> combustionEngines;  // v51
    bool empty() const { return shafts.empty() && hydraulicNodes.empty() && pipes.empty(); }
};

// ノイズ生成の値（fbm）。テレインの形は持たず、「ノイズで生成」の道具と、
// 旧形式の <terrain>（data 無し、seed などを属性に持つ文書）の互換読込が使う。
// 既定値は src/terrain の TerrainParams と揃えてある（octaves 0 = 平ら）。
struct TerrainNoiseParams {
    std::uint32_t seed = 0;       // ノイズの種。同じ種なら同じ地形
    int octaves = 5;              // fbm の重ね数。0 = 平ら
    double gain = 0.5;            // オクターブごとの振幅の倍率
    double lacunarity = 2.0;      // オクターブごとの周波数の倍率
    double scale = 80.0;          // 最も大きなうねりの波長 (m)
};

// ---- 描画品質（シーン文書の <visual>）---------------------------------------
// 「どう撮るか」をシーンの一部として持つ。ライトと材質が「何がどう光るか」
// なら、こちらはカメラとフィルム（露出・トーンマップ）と後処理（AA・AO・
// ブルーム・反射）の設定で、Filament の View / Camera / ColorGrading に
// そのまま渡る値。既定値は**これまでの見た目そのまま**（後処理はどれも
// 切ってあり、露出も Filament の既定と同じ f/16・1/125・ISO100）なので、
// <visual> を書いていない文書の絵は変わらない。
//
// 実際の適用は Renderer::setRenderSettings（RENDER スレッド）。ここは値の
// 入れ物で、Chrono も Filament も出てこない。
struct RenderDesc {
    // ---- <quality>: 影とアンチエイリアス
    int shadowMap = 1024;          // 影のテクスチャの一辺（512〜4096）
    int cascades = 1;              // 平行光のカスケード分割（1〜4）
    std::string shadow = "pcf";    // pcf / dpcf / pcss / vsm
    bool contactShadows = false;   // 接地部の細かい影（スクリーン空間）
    int msaa = 1;                  // 1 = 無効、2 / 4 / 8
    bool taa = false;              // テンポラル AA（静止画は綺麗、速い動きは残像）
    bool fxaa = true;              // 後処理の AA（軽い）
    // ---- <postprocess>
    bool postProcess = true;       // false = トーンマップも AA も通さない生の絵
    bool ssao = false;             // アンビエントオクルージョン（接地影・隅の陰り）
    double ssaoIntensity = 1.0;
    double bloom = 0.0;            // 0 = 無効。明るい所のにじみ（0.05〜0.2 程度）
    bool ssr = false;              // スクリーン空間反射（床の映り込み）
    double dof = 0.0;              // 被写界深度: 合焦距離 m（0 = 無効）
    double dofBlur = 1.0;          // ぼけの強さ（錯乱円の倍率）
    double vignette = 0.0;         // 0 = 無効。周辺光量落ち（0.2〜0.4 が自然）
    // ---- <exposure>: 物理カメラの露出（写真と同じ 3 つの値）
    double aperture = 16.0;        // F 値（小さいほど明るい）
    double shutter = 125.0;        // シャッター速度の分母（1/125 秒）
    double sensitivity = 100.0;    // ISO
    // ---- <grading>: フィルム（トーンマップ）と色
    std::string tonemap = "aceslegacy";  // aceslegacy / aces / filmic / agx /
                                         // pbrneutral / linear
    double contrast = 1.0;
    double saturation = 1.0;
    double temperature = 0.0;      // -1（青く）〜 +1（暖かく）
    double tint = 0.0;             // -1（緑）〜 +1（マゼンタ）
};

// 有限でない値（NaN と ±∞）は既定値（RenderDesc の初期値）。
inline RenderDesc clampRender(RenderDesc r) {
    const RenderDesc d;
    const auto cl = clampOrFallback;
    // 影のテクスチャは 2 のべき乗に丸める（Filament は任意の値も受けるが、
    // 端数のサイズは意味が無いうえに気付きにくい）。
    r.shadowMap = std::clamp(r.shadowMap, 256, 4096);
    int pow2 = 256;
    while (pow2 * 2 <= r.shadowMap) pow2 *= 2;
    r.shadowMap = pow2;
    r.cascades = std::clamp(r.cascades, 1, 4);
    if (r.shadow != "pcf" && r.shadow != "dpcf" && r.shadow != "pcss" &&
        r.shadow != "vsm") {
        r.shadow = "pcf";
    }
    // MSAA は 1 / 2 / 4 / 8 のみ。
    if (r.msaa < 2) r.msaa = 1;
    else if (r.msaa < 4) r.msaa = 2;
    else if (r.msaa < 8) r.msaa = 4;
    else r.msaa = 8;
    r.ssaoIntensity = cl(r.ssaoIntensity, 0.0, 4.0, d.ssaoIntensity);
    r.bloom = cl(r.bloom, 0.0, 1.0, d.bloom);
    r.dof = cl(r.dof, 0.0, 1000.0, d.dof);
    r.dofBlur = cl(r.dofBlur, 0.0, 8.0, d.dofBlur);
    r.vignette = cl(r.vignette, 0.0, 1.0, d.vignette);
    r.aperture = cl(r.aperture, 0.5, 64.0, d.aperture);
    r.shutter = cl(r.shutter, 1.0, 16000.0, d.shutter);
    r.sensitivity = cl(r.sensitivity, 10.0, 204800.0, d.sensitivity);
    if (r.tonemap != "aceslegacy" && r.tonemap != "aces" &&
        r.tonemap != "filmic" && r.tonemap != "agx" &&
        r.tonemap != "pbrneutral" && r.tonemap != "linear") {
        r.tonemap = "aceslegacy";
    }
    r.contrast = cl(r.contrast, 0.0, 2.0, d.contrast);
    r.saturation = cl(r.saturation, 0.0, 2.0, d.saturation);
    r.temperature = cl(r.temperature, -1.0, 1.0, d.temperature);
    r.tint = cl(r.tint, -1.0, 1.0, d.tint);
    return r;
}

// 使い分けの分かっている 3 つの組み合わせ。ブラウザの「Draft / Standard /
// Photo」ボタンは名前だけを送り、中身の定義は**ここ 1 か所**が持つ
// （UI とサーバーで別々に持つと必ずずれる）。押したあと個別の値を
// 上書きできるのは edit.render が部分更新だから。
inline RenderDesc renderPreset(const std::string& name) {
    RenderDesc r;
    if (name == "draft") {
        // 速さ優先。大量の剛体を回しながら見るとき。
        r.shadowMap = 512;
        r.fxaa = true;
        return r;
    }
    if (name == "photo") {
        // 写実優先。1 フレームの絵の質が欲しいとき（見た目の確認・記録用の
        // 動画）。MSAA 4x を軸にして、TAA は既定では入れない - 速く動く
        // 剛体で残像が出るため（静止画なら taa="true" の方が綺麗）。
        r.shadowMap = 2048;
        r.cascades = 3;
        r.shadow = "pcss";
        r.contactShadows = true;
        r.msaa = 4;
        r.fxaa = true;
        r.ssao = true;
        r.ssaoIntensity = 1.2;
        r.bloom = 0.08;
        r.ssr = true;
        r.vignette = 0.25;
        r.tonemap = "aces";
        r.contrast = 1.05;
        r.saturation = 1.02;
        return r;
    }
    return r;  // "standard"（＝既定値。これまでの見た目）
}

// ---- カメラ -----------------------------------------------------------------
// 1 台ぶんの姿勢。実体（CameraObject）と同じオービット表現のまま保存する。
// UI が見せる「位置・向き」へは Scene.cpp が変換する（eye = target + radius *
// 軌道ベクトル、pitch/yaw ⇄ elevation/azimuth）。active=false のスロットは
// 「削除された」カメラ: エンドポイントは起動時にカメラのスロット数（config.json の maxCameras）ぶん作られるので、
// 実行中の追加・削除はこのフラグの上げ下げになる。
struct CameraPose {
    double azimuth = 0.66;    // ラジアン（Y 軸まわり）
    double elevation = 0.34;  // ラジアン（水平から上向き）
    double radius = 12.0;     // 注視点までの距離 (m)
    Vec3d target{0.0, 1.0, 0.0};
    bool active = true;
    // ---- XR カメラ（一人称のリグ。xr/XrTypes.h・xr/XrRig.h）--------------------
    // xr = true のスロットはオービットの値を使わず、足元の位置 xrPos と向き xrYaw
    // （度。0 = +Z を向く、180 = -Z を向く = エディタのカメラの「回転 Y」と同じ約束）に
    // 頭の姿勢を足して見る。xrBody >= 0 ならその物に載る（xrPos / xrYaw はその物の
    // ローカル）。保存で物の番号を詰めるときは付け替える（耳 = <audiolistener> と同じ）。
    bool xr = false;
    Vec3d xrPos{0.0, 0.0, 0.0};
    double xrYaw = 180.0;
    int xrBody = -1;
    // メンバ xr（bool）と名前空間 xr が重なるので完全修飾で書く。
    ::wizengine::xr::RigDesc rig;
};

// ---- イベントグラフ（ノードベースのイベント設計）---------------------------
// Node-RED 風の「トリガー → アクション」グラフ。ノードは値だけの設計図で、
// 実行（トリガー判定とアクション適用）はシミュレート中に物理スレッドが行う
// （Scene::runEventGraph）。アクションが変えた色や強さは「実行時の上書き」で、
// desc（設計値）は書き換えない - シミュレートを止めると全部元に戻る。
// 姿勢が desc へ戻るのと同じ原則。
enum class NodeKind {
    // トリガー（右の出力ポートから発火）
    OnCollision,  // 対象オブジェクトが何かに「新しく」触れた（接触の立ち上がり）
    OnSimStart,   // シミュレート開始の最初のステップ
    OnTimer,      // seconds ごとに繰り返し
    OnGrab,       // マウス / タッチ / XR の手で掴んでいる間、毎ステップ（掴んだ物が文脈に乗る）。
                  // text = 受ける入力の種類（"mouse|touch|hand" の一部、空 = どれでも。
                  // XML では source 属性。normalizeGrabSource）
    OnJointBreak, // ジョイント（target、-1 = どれでも）が破断した（breakForce）
    // シミュレート中の毎ステップ（= 物理のフレーム）。カメラを追わせる・
    // 毎フレーム力を掛ける、など「ずっと効かせたい」アクションの起点。
    OnUpdate,
    // アクション（左の入力ポートで受ける）
    SetColor,        // オブジェクトの色を color へ（実行時のみ）
    ApplyImpulse,    // オブジェクトに速度変化 vec (m/s) を与える
    SetFixed,        // value != 0 で固定、0 で解除（実行時のみ）
    GrabPull,        // 掴んでいる物をカーソル / 手へ引き寄せる（value = 強さ倍率）
    SetLightColor,   // ライトの色を color へ（実行時のみ）
    SetLightIntensity,  // ライトの強さを value へ（実行時のみ）
    // ---- カメラ（target = カメラ番号）。どれも「そのステップのカメラへの
    // 注文」で、実際にカメラを動かすのは RENDER スレッド（描画と同じ補間
    // した姿勢から = 追わせても映像の中で物が震えない）。注文が途切れて
    // CameraHold 秒たつと、カメラはその場で手放される（マウスで動かせる）。
    // 毎フレーム（OnUpdate）から繋げば追い続け、1 回だけの発火ならそこを
    // 向いて止まる。シミュレートを止めると掛かる前の視点へ戻る。
    CameraLookAt,    // 注視点をオブジェクト other に（value = 高さのずれ m）
    SetVelocity,     // オブジェクトの速度を vec (m/s) に（value != 0 なら加算）
    SetMotor,        // ジョイント target のモータ目標値を value に（実行時のみ）
    // 方位をオブジェクト other の後ろへ回す（後ろ = ボディの +Z、車両の
    // 前 = -Z の約束）。seconds = 回り込みの遅れ（時定数 s、0 = 遅れなし）、
    // value = 後ろからずらす角度（度。90 = 右横、180 = 前から）。
    CameraBehind,
    // 注視点からの距離と仰角（vec.x = 距離 m、vec.y = 仰角 度。どちらも
    // 0 = マウス操作のまま）。
    CameraOrbit,
    // ---- UI（target = Canvas の番号。-1 = トリガーが渡した Canvas / 何でも）。
    // 要素は element（名前。空 = トリガーが渡した要素 / 何でも）で指す。
    OnUiClick,   // ボタンが押された（シミュレート中、押して離した 1 回）
    // 要素の性質 prop（名前 = UI の性質の表）を書き換える（実行時のみ）。値は性質の型で
    // 決まる欄に置く（ui::nodeField: value / vec / color / text）。
    SetUiProp,
    // ---- オーディオ（target = オブジェクト。-1 = 付けた相手 / トリガーが渡した物）。
    // element = 音源の名前（空 = その物に付いている音源の全部。名前があれば、その名前で
    // その物かワールドに付いている音源）。音はサーバーで作る（document/AudioTypes.h）。
    PlayAudio,   // Unity の AudioSource.Play / PlayOneShot（loop でない音源は重ねて鳴る）
    StopAudio,   // AudioSource.Stop
    // ---- メッセージ（シミュレート中に外から名前で届く合図 = Scene::postMessage）。
    // element = 受けるメッセージの名前（空 = どの名前でも）。送り手はシミュレートの AI
    // （ai.operate の message）と event.send コマンド。文脈は付け先だけ。
    OnMessage,
    // ---- マウスの入力（シミュレート中。どのカメラのページから来たかが文脈に乗る）。
    // ブラウザと Window の窓が送る `mouse` コマンドから、**INPUT スレッドがその場で**
    // 評価する（物理のステップを待たない = 一時停止中も効き、遅れも組み込みの操作と同じ。
    // Scene::runInputEvents）。エディタモードと、シミュレート中のエディタカメラではイベントを
    // 通らず組み込みの操作（CameraControlComponent）。左ドラッグ（Ctrl 無し）は物を掴む方（OnGrab）で、ここへは
    // 来ない。text = 押していなければならない修飾キー（"ctrl" / "shift" / "alt" を + で
    // つなぐ。空 = 問わない）。
    OnMouseDrag,  // ドラッグした（element = ボタン "left" / "middle" / "right"、空 = どれでも）
    OnWheel,      // ホイールを回した（刻み数が文脈に乗る）
    // ---- 入力の量でカメラを動かす（target = カメラ番号、-1 = 入力が来たページのカメラ）。
    // value = 感度の倍率（0 = 1 倍、負で向きが逆）。量はトリガーが渡した移動量 / 刻み数。
    // マウス以外（キー・ボタンなど）から繋ぐと vec の x（右 / 寄る）・y（上）だけ動かす: 回すのは度、
    // 平行移動は px、寄るのは刻み。押している間（hold）と毎フレームは 1 秒あたり。XML では step。
    CameraRotate,  // 注視点のまわりに回す（1 px = 0.005 rad。組み込みの操作と同じ）
    CameraPan,     // 平行移動（px のまま = 組み込みの操作と同じ）
    CameraZoom,    // 寄る / 離れる（1 刻み = 距離 ×e^0.12。手前へ回すと離れる）
    // ---- シーン（Unity の SceneManager.LoadScene）。element = 切り替え先のシーンの名前
    // （assets/scenes/<名前>.xml。空 = 今のシーンを読み直して最初から）。シミュレート中に
    // 発火したら、そのステップの終わりに読み込んでシミュレートを新しいシーンで始め直す
    // （Scene::switchSceneTo）。シミュレートを止める（エディタへ戻る）と、切り替える前の
    // シーンへ戻る = Unity の Play モードと同じ。XML では scene 属性。
    // フェード（暗転）: value = 使うか（0 / 1、既定 0 = その場で切り替える）、seconds =
    // 暗くなるまでの秒数（明けるのも同じ、既定 kSceneFadeSeconds）、color = 塗る色（リニア、
    // 既定 = 黒）。XML では fade / fadetime / fadergba（SceneSwitch.cpp の冒頭）。
    LoadScene,
    // ---- XR（OpenXR の HMD）: 視点の位置合わせ。今の頭の水平位置と向きを、HMD で見ている
    // XR カメラの足元とリグの前へ合わせる（CameraObject::xrRecenter。合わせるのは次に描く
    // フレーム）。STAGE 空間の原点はプレイエリアの中心なので、座った場所に視点を合わせるとき
    // に使う（「体験者を座らせてから押す」ボタン・開始など、いつ合わせるかはシーンが決める）。
    // HMD の無い起動では何もしない。target は持たない。
    XrRecenter,
    // ホストがこのシーンに許可したコマンドの名前（element）。実行ファイルや引数は持たない。
    RunCommand,
    // ---- glTF のアニメーション（target = オブジェクト。-1 = 付けた相手 / トリガーが渡した物）。
    // text = クリップの名前（UTF-8 のまま。element は英数字だけになるので使わない）。
    // 対象に付いたプレハブの glTF の部品のうち、そのクリップを持つ物に効く。設計のモーション
    // （PartDesc::anim）は書き換えず、シミュレートを止めると戻る（Scene::playMotion）。
    PlayAnim,   // クリップを流す（text 空 = 設計のモーションへ戻す）。prop = 流し方
                // （normalizeAnimMode）、seconds = つなぎの秒数、value != 0 = 同じクリップを
                // 流している最中でも最初からやり直す（XML では clip / mode / fade / restart）
    OnAnimEnd,  // once / hold のクリップが最後まで流れた（text 空 = どれでも。割り込まれた物と
                // loop では発火しない）。同じステップで次の PlayAnim を流せる
    // 手・カーソル・指が物に触れた（掴みとは別。固定の物・掴めない物にも手で触れられる。
    // Scene::collectTouches）。text = 受ける入力の種類（OnGrab と同じ）、prop = どの動きで発火
    // するか（normalizeTouchGesture）、value = stroke の 1 回ぶんの長さ (m)
    // （XML では source / gesture / distance）
    OnTouch,
    // 見ている人（Scene::viewerCamera の目。HMD なら頭）が、物から value (m) より近くへ来た /
    // 離れた（prop = enter / leave。normalizeNearWhen）。距離は水平だけ = 目の高さや物の背丈で
    // 変わらない。XML では distance / when。
    OnNear,
    // 計算式へ送る: 変数 var:<element> に value を書く（prop = 送り方。normalizeVarMode）。計算式が
    // 入力（キー・パッド・HMD・UI のボタン）とできごと（触れた・ぶつかった）を知る唯一の口。
    // スティックとトリガーの量から繋ぐと value × 量。XML では var / value / mode。
    SetVar,
    // キーボードのキー / ゲームパッドのボタンを押した・離した・押している間（prop = press /
    // release / hold。normalizePressWhen）。element = キー（core/KeyName.h）/ ボタン（core/PadState.h）
    // の名前、空 = どれでも。OnPad の value = パッドの番号（1〜4、0 = どれでも）。
    // OnPad と OnHand の element はスティックなどの量（pad::padAxes / handAxes）でもよく、0 でない間
    // 毎ステップ発火する（nodeAxis）。XML では key / button / axis / pad / when。
    OnKey,
    OnPad,
    // HMD の左右のコントローラのボタン（prop は OnPad と同じ）。element = ボタン（pad::handButtons の
    // 名前、空 = どれでも）、text = "left" / "right"（空 = どちらの手でも）。XML では button / axis / hand / when。
    OnHand,
    // アプリの操作。prop = 何をするか（appControlNames）、element = opentable の表の名前（空 = ダイアログで
    // 選ばせる）。どのシーンにも効く決まったキーは無い = シーンが OnKey などから繋ぐ。XML では do / table。
    AppControl,
};

// AppControl の操作: 一時停止 / 再開、最初から、時間を 1 段遅く / 速く、音を消す / 戻す、表の CSV を
// 選ぶダイアログ、アプリの終了。
inline const std::array<const char*, 7>& appControlNames() {
    static const std::array<const char*, 7> t = {"pause", "reset", "slower", "faster",
                                                 "mute",  "opentable", "quit"};
    return t;
}
// 知らない名前は空（何もしない）。
inline std::string normalizeAppControl(const std::string& s) {
    const std::string low = toLowerAscii(s);
    for (const char* n : appControlNames()) {
        if (low == n) return low;
    }
    return std::string();
}
// OnHand の手。知らない名前は空（どちらでも）。
inline std::string normalizeHandSide(const std::string& s) {
    const std::string low = toLowerAscii(s);
    return low == "left" || low == "right" ? low : std::string();
}

// OnKey / OnPad の動き: press = 押した瞬間 / release = 離した瞬間 / hold = 押している間、毎ステップ。
// 知らない名前は press。
inline std::string normalizePressWhen(const std::string& s) {
    const std::string low = toLowerAscii(s);
    return low == "release" || low == "hold" ? low : std::string("press");
}

// SetVar の送り方: 空 = 置き換える / add = 今の値に足す（回数）/ while = 発火しているステップだけその値、
// ほかは 0（同じ変数へ送る物は足し合わせる。hold なら押している間、press なら 1 ステップの合図）。
inline std::string normalizeVarMode(const std::string& s) {
    const std::string low = toLowerAscii(s);
    return low == "add" || low == "while" ? low : std::string();
}

// OnNear の向き。知らない名前は enter。
inline std::string normalizeNearWhen(const std::string& s) {
    return toLowerAscii(s) == "leave" ? std::string("leave") : std::string("enter");
}
// 近いとみなす距離の既定値と範囲。離れたとするのは、この距離の kNearLeaveRatio 倍より遠く
// （境目で近づいた・離れたを繰り返さない）。
constexpr double kNearMeters = 1.5;
constexpr double kMinNearMeters = 0.1;
constexpr double kMaxNearMeters = 1000.0;
constexpr double kNearLeaveRatio = 1.1;

// OnTouch の動き: enter = 触れた瞬間 / leave = 離れた瞬間 / stroke = 触れたまま一定の長さを
// 動かすごと。知らない名前は enter。
enum class TouchGesture { Enter, Leave, Stroke };
inline const char* touchGestureName(TouchGesture g) {
    switch (g) {
        case TouchGesture::Enter: return "enter";
        case TouchGesture::Leave: return "leave";
        case TouchGesture::Stroke: return "stroke";
    }
    return "";
}
inline std::string normalizeTouchGesture(const std::string& s) {
    const std::string low = toLowerAscii(s);
    return low == "leave" || low == "stroke" ? low : std::string("enter");
}
// stroke の 1 回ぶんの長さの既定値と範囲（ブラウザの追加と XML の読み込みが同じ値から始まる）。
constexpr double kTouchStrokeMeters = 0.15;
constexpr double kMinTouchStrokeMeters = 0.02;
constexpr double kMaxTouchStrokeMeters = 5.0;

// PlayAnim の流し方: once = 1 回流して設計のモーションへ戻る / loop = 流し続ける / hold = 1 回
// 流して最後の姿勢で止まる。知らない名前は once。
inline std::string normalizeAnimMode(const std::string& s) {
    const std::string low = toLowerAscii(s);
    return low == "loop" || low == "hold" ? low : std::string("once");
}
// 新しく作る PlayAnim のつなぎの秒数（ブラウザの追加と XML の読み込みが同じ値から始まる）。
constexpr double kAnimFadeSeconds = 0.25;
constexpr double kMaxAnimFadeSeconds = 5.0;

// マウスの入力のトリガーか（INPUT スレッドで評価する種類。物理のステップでは見ない）。
inline bool nodeIsInput(NodeKind k) {
    return k == NodeKind::OnMouseDrag || k == NodeKind::OnWheel;
}
// 入力の量でカメラを動かすアクションか。
inline bool nodeIsCameraInput(NodeKind k) {
    return k == NodeKind::CameraRotate || k == NodeKind::CameraPan ||
           k == NodeKind::CameraZoom;
}
// キー・パッド・HMD のボタンのトリガーか。
inline bool nodeIsButton(NodeKind k) {
    return k == NodeKind::OnKey || k == NodeKind::OnPad || k == NodeKind::OnHand;
}
// 一時停止の間も動くアクションか（物理を触らない物。Scene::runIdleInput）。
inline bool nodeRunsIdle(NodeKind k) { return k == NodeKind::AppControl || nodeIsCameraInput(k); }
// 新しく作るノードの、キーで動かす量（x = 右 / 寄る）。
constexpr double kCameraStepDegrees = 45.0;
constexpr double kCameraStepPx = 200.0;
constexpr double kCameraStepNotches = 5.0;
// 入力の量の換算（組み込みの操作と同じ値 = エディタとシミュレートで手触りを揃える）。
constexpr double kInputRotateRadPerPx = 0.005;
constexpr double kInputZoomPerNotch = 0.12;

// ボタンの名前 ⇄ 番号（0 = 左、1 = 中、2 = 右。ブラウザの PointerEvent.button と同じ）。
// 空・知らない名前は -1（どれでも）。
inline int inputButtonFromName(const std::string& s) {
    if (s == "left") return 0;
    if (s == "middle") return 1;
    if (s == "right") return 2;
    return -1;
}
inline const char* inputButtonName(int b) {
    switch (b) {
        case 0: return "left";
        case 1: return "middle";
        case 2: return "right";
        default: return "";
    }
}
// 修飾キーの並び（"ctrl+shift" など）の正規化: 知っている名前だけを ctrl → shift → alt の
// 順に + でつなぐ（大文字・空白・区切りの違いを吸収し、知らない名前は落とす）。
inline std::string normalizeInputKeys(const std::string& s) {
    const std::string low = toLowerAscii(s);
    auto has = [&low](const char* w) { return low.find(w) != std::string::npos; };
    std::string out;
    auto add = [&out](const char* w) {
        if (!out.empty()) out += "+";
        out += w;
    };
    if (has("ctrl") || has("control")) add("ctrl");
    if (has("shift")) add("shift");
    if (has("alt")) add("alt");
    return out;
}
// OnGrab が受ける入力の種類（掴んだのがマウス / タッチ / XR の手のどれか）。既定の
// pickup は "mouse|hand"、pickup_touch は "touch" = 1 つの掴みを 2 本が両方引かない。
enum class GrabSource { Mouse, Touch, Hand };
inline const char* grabSourceName(GrabSource s) {
    switch (s) {
        case GrabSource::Mouse: return "mouse";
        case GrabSource::Touch: return "touch";
        case GrabSource::Hand: return "hand";
    }
    return "";
}
// 種類の並び（"mouse|hand" など）の正規化: 知っている名前だけを mouse → touch → hand の
// 順に | でつなぐ（大文字・区切りの違いを吸収し、知らない名前は落とす）。3 つとも書いたら
// 空（= どれでも）。
inline std::string normalizeGrabSource(const std::string& s) {
    const std::string low = toLowerAscii(s);
    auto has = [&low](const char* w) { return low.find(w) != std::string::npos; };
    const bool m = has("mouse");
    const bool t = has("touch");
    const bool h = has("hand");
    if (m && t && h) return std::string();
    std::string out;
    auto add = [&out](const char* w) {
        if (!out.empty()) out += "|";
        out += w;
    };
    if (m) add("mouse");
    if (t) add("touch");
    if (h) add("hand");
    return out;
}
// 並び（正規化済み）がこの種類を受けるか。空 = どれでも。
inline bool grabSourceMatches(const std::string& sources, GrabSource s) {
    return sources.empty() || sources.find(grabSourceName(s)) != std::string::npos;
}
// 書いた修飾キーを全部押しているか（書いていないキーは問わない）。
inline bool inputKeysHeld(const std::string& keys, bool ctrl, bool shift, bool alt) {
    if (keys.find("ctrl") != std::string::npos && !ctrl) return false;
    if (keys.find("shift") != std::string::npos && !shift) return false;
    if (keys.find("alt") != std::string::npos && !alt) return false;
    return true;
}

// カメラのアクションの注文が途切れてから手放すまでの秒数。物理が遅れて
// 数ステップ来ないあいだに手放して、カメラが一瞬だけマウスの位置へ戻る
// ことがないよう少し余裕を持たせる。
constexpr double kCameraHoldSeconds = 0.25;
// 新しく作るカメラのアクションの既定値（NodeDesc の既定は他の種類向け）。
// ブラウザの追加と XML の読み込みが同じ値から始まるよう 1 か所に置く。
constexpr double kBehindSmooth = 0.3;   // s
constexpr double kOrbitDistance = 8.0;  // m
constexpr double kOrbitElevation = 15.0;  // 度
// シーンの切り替え（LoadScene）のフェードの秒数の既定値（暗くなるまで。明けるのも同じ）。
// 同じくブラウザの追加と XML の読み込みがこの値から始まる。
constexpr double kSceneFadeSeconds = 0.5;

inline const char* nodeKindName(NodeKind k) {
    switch (k) {
        case NodeKind::OnSimStart: return "onStart";
        case NodeKind::OnTimer: return "onTimer";
        case NodeKind::OnGrab: return "onGrab";
        case NodeKind::SetColor: return "setColor";
        case NodeKind::GrabPull: return "grabPull";
        case NodeKind::ApplyImpulse: return "impulse";
        case NodeKind::SetFixed: return "setFixed";
        case NodeKind::SetLightColor: return "lightColor";
        case NodeKind::SetLightIntensity: return "lightIntensity";
        case NodeKind::CameraLookAt: return "cameraLookAt";
        case NodeKind::OnJointBreak: return "onJointBreak";
        case NodeKind::SetVelocity: return "setVelocity";
        case NodeKind::SetMotor: return "setMotor";
        case NodeKind::OnUpdate: return "onUpdate";
        case NodeKind::CameraBehind: return "cameraBehind";
        case NodeKind::CameraOrbit: return "cameraOrbit";
        case NodeKind::OnUiClick: return "onUiClick";
        case NodeKind::SetUiProp: return "setUiProp";
        case NodeKind::PlayAudio: return "playAudio";
        case NodeKind::StopAudio: return "stopAudio";
        case NodeKind::OnMessage: return "onMessage";
        case NodeKind::OnMouseDrag: return "onMouseDrag";
        case NodeKind::OnWheel: return "onWheel";
        case NodeKind::CameraRotate: return "cameraRotate";
        case NodeKind::CameraPan: return "cameraPan";
        case NodeKind::CameraZoom: return "cameraZoom";
        case NodeKind::LoadScene: return "loadScene";
        case NodeKind::RunCommand: return "runCommand";
        case NodeKind::XrRecenter: return "xrRecenter";
        case NodeKind::PlayAnim: return "playAnim";
        case NodeKind::OnAnimEnd: return "onAnimEnd";
        case NodeKind::OnTouch: return "onTouch";
        case NodeKind::OnNear: return "onNear";
        case NodeKind::SetVar: return "setVar";
        case NodeKind::OnKey: return "onKey";
        case NodeKind::OnPad: return "onPad";
        case NodeKind::OnHand: return "onHand";
        case NodeKind::AppControl: return "appControl";
        case NodeKind::OnCollision: break;
    }
    return "onCollision";
}
inline NodeKind nodeKindFromName(const std::string& s, NodeKind fallback) {
    if (s == "onCollision" || s == "collision") return NodeKind::OnCollision;
    if (s == "onStart" || s == "start") return NodeKind::OnSimStart;
    if (s == "onTimer" || s == "timer") return NodeKind::OnTimer;
    if (s == "onGrab" || s == "grab") return NodeKind::OnGrab;
    if (s == "setColor" || s == "color") return NodeKind::SetColor;
    if (s == "grabPull" || s == "pull") return NodeKind::GrabPull;
    if (s == "impulse" || s == "push") return NodeKind::ApplyImpulse;
    if (s == "setFixed" || s == "fixed") return NodeKind::SetFixed;
    if (s == "lightColor") return NodeKind::SetLightColor;
    if (s == "lightIntensity") return NodeKind::SetLightIntensity;
    if (s == "cameraLookAt" || s == "lookAt") return NodeKind::CameraLookAt;
    if (s == "onJointBreak" || s == "jointBreak") return NodeKind::OnJointBreak;
    if (s == "setVelocity" || s == "velocity") return NodeKind::SetVelocity;
    if (s == "setMotor" || s == "motor") return NodeKind::SetMotor;
    if (s == "onUpdate" || s == "update" || s == "everyFrame") return NodeKind::OnUpdate;
    if (s == "cameraBehind" || s == "behind") return NodeKind::CameraBehind;
    if (s == "cameraOrbit" || s == "orbit") return NodeKind::CameraOrbit;
    if (s == "onUiClick" || s == "uiClick") return NodeKind::OnUiClick;
    if (s == "setUiProp" || s == "uiProp") return NodeKind::SetUiProp;
    if (s == "onMessage" || s == "message") return NodeKind::OnMessage;
    if (s == "onMouseDrag" || s == "mouseDrag") return NodeKind::OnMouseDrag;
    if (s == "onWheel" || s == "wheel") return NodeKind::OnWheel;
    if (s == "cameraRotate") return NodeKind::CameraRotate;
    if (s == "cameraPan") return NodeKind::CameraPan;
    if (s == "cameraZoom") return NodeKind::CameraZoom;
    if (s == "playAudio" || s == "playSound" || s == "play") return NodeKind::PlayAudio;
    if (s == "stopAudio" || s == "stopSound" || s == "stop") return NodeKind::StopAudio;
    if (s == "loadScene" || s == "switchScene") return NodeKind::LoadScene;
    if (s == "runCommand") return NodeKind::RunCommand;
    if (s == "xrRecenter" || s == "recenter") return NodeKind::XrRecenter;
    if (s == "playAnim") return NodeKind::PlayAnim;
    if (s == "onAnimEnd" || s == "animEnd") return NodeKind::OnAnimEnd;
    if (s == "onTouch") return NodeKind::OnTouch;
    if (s == "onNear") return NodeKind::OnNear;
    if (s == "setVar") return NodeKind::SetVar;
    if (s == "onKey") return NodeKind::OnKey;
    if (s == "onPad") return NodeKind::OnPad;
    if (s == "onHand") return NodeKind::OnHand;
    if (s == "appControl") return NodeKind::AppControl;
    return fallback;
}

// トリガーかアクションか。ワイヤーは「トリガー → アクション」の向きだけ。
inline bool nodeIsTrigger(NodeKind k) {
    return k == NodeKind::OnCollision || k == NodeKind::OnSimStart ||
           k == NodeKind::OnTimer || k == NodeKind::OnGrab ||
           k == NodeKind::OnJointBreak || k == NodeKind::OnUpdate ||
           k == NodeKind::OnUiClick || k == NodeKind::OnMessage ||
           k == NodeKind::OnAnimEnd || k == NodeKind::OnTouch || k == NodeKind::OnNear ||
           nodeIsButton(k) || nodeIsInput(k);
}

// ノードの target 欄が指す種別。番号の検証・削除時の掃除・保存時の詰め替えは
// 全部これで分岐する（object と light は保存で番号が詰まるため。joint は
// 端点の消えたものが保存で落ちるので、これも詰め替えが要る。canvas は UI の Canvas の
// 番号で、保存で詰まる）。
enum class NodeTargetKind { None, Object, Light, Camera, Joint, Canvas };

inline NodeTargetKind nodeTargetKind(NodeKind k) {
    switch (k) {
        case NodeKind::OnCollision:
        case NodeKind::OnGrab:
        case NodeKind::SetColor:
        case NodeKind::ApplyImpulse:
        case NodeKind::SetFixed:
        case NodeKind::GrabPull: return NodeTargetKind::Object;
        case NodeKind::SetLightColor:
        case NodeKind::SetLightIntensity: return NodeTargetKind::Light;
        case NodeKind::CameraLookAt:
        case NodeKind::CameraBehind:
        case NodeKind::CameraOrbit:
        case NodeKind::CameraRotate:
        case NodeKind::CameraPan:
        case NodeKind::CameraZoom: return NodeTargetKind::Camera;
        case NodeKind::SetVelocity:
        case NodeKind::PlayAudio:
        case NodeKind::StopAudio:
        case NodeKind::PlayAnim:
        case NodeKind::OnAnimEnd:
        case NodeKind::OnTouch:
        case NodeKind::OnNear: return NodeTargetKind::Object;
        case NodeKind::OnJointBreak:
        case NodeKind::SetMotor: return NodeTargetKind::Joint;
        case NodeKind::OnUiClick:
        case NodeKind::SetUiProp: return NodeTargetKind::Canvas;
        case NodeKind::OnSimStart:
        case NodeKind::OnTimer:
        case NodeKind::OnUpdate:
        case NodeKind::OnMessage:
        case NodeKind::OnMouseDrag:
        case NodeKind::OnWheel:
        case NodeKind::LoadScene:
        case NodeKind::RunCommand:
        case NodeKind::SetVar:
        case NodeKind::OnKey:
        case NodeKind::OnPad:
        case NodeKind::OnHand:
        case NodeKind::AppControl:
        case NodeKind::XrRecenter: break;
    }
    return NodeTargetKind::None;
}

// UI のノードか（Canvas を番号で指す種類。element / prop / text の欄を使う。XML の読み書きの
// 分岐はこれで判定する = UI のノードを足しても分岐を直さない）。
inline bool nodeIsUi(NodeKind k) { return nodeTargetKind(k) == NodeTargetKind::Canvas; }
// 受ける入力の種類（text = mouse|touch|hand）を持つトリガーか。XML では source 属性。
inline bool nodeHasGrabSource(NodeKind k) { return k == NodeKind::OnGrab || k == NodeKind::OnTouch; }
// オーディオのノードか（element = 音源の名前を使う）。
inline bool nodeIsAudio(NodeKind k) { return k == NodeKind::PlayAudio || k == NodeKind::StopAudio; }
// メッセージのトリガーか（element = 受けるメッセージの名前を使う。XML では message 属性）。
inline bool nodeIsMessage(NodeKind k) { return k == NodeKind::OnMessage; }
// シーンの切り替えか（element = 切り替え先のシーンの名前を使う。XML では scene 属性）。
inline bool nodeIsScene(NodeKind k) { return k == NodeKind::LoadScene; }
// glTF のアニメーションのノードか（text = クリップの名前を使う。XML では clip 属性）。
inline bool nodeIsAnim(NodeKind k) { return k == NodeKind::PlayAnim || k == NodeKind::OnAnimEnd; }

// other 欄がオブジェクト番号を指すか（OnCollision の相手フィルタと
// CameraLookAt / CameraBehind の相手）。削除時の掃除と保存時の詰め替えに使う。
inline bool nodeOtherIsObject(NodeKind k) {
    return k == NodeKind::OnCollision || k == NodeKind::CameraLookAt ||
           k == NodeKind::CameraBehind;
}

// 1 個のノード。id はグラフ内で一意（削除しても再利用しない - ワイヤーが
// 別のノードを指し直してしまうため）。使わない欄は既定値のまま持つ:
// 種類ごとに構造体を分けるより、UI・JSON・実行の全部が単純になる。
struct NodeDesc {
    int id = 0;
    NodeKind kind = NodeKind::OnCollision;
    double x = 40.0, y = 40.0;  // ノードエディタのキャンバス座標 (px)
    // 対象番号。nodeTargetKind(kind) の種別を指す。-1 は「明示しない」で、
    // 意味は**そのノードが走っている文脈**で決まる（EventAssetDesc の項を
    // 参照）: オブジェクトに付いたアセットなら「自分」、トリガーが対象を
    // 渡してきたなら「その物」（OnGrab が掴んだ物・OnCollision が触れた物）、
    // どちらも無ければ OnCollision は「どのオブジェクトでも」、アクションは
    // 「未設定（何もしない）」。
    int target = -1;
    // OnCollision: 相手のフィルタ（-2 = 何でも, -1 = 地面, n = オブジェクト）。
    // CameraLookAt / CameraBehind: 相手のオブジェクト番号（-1 = 文脈の物）。
    int other = -2;
    double seconds = 1.0;  // OnTimer の間隔 / CameraBehind の回り込みの遅れ / PlayAnim のつなぎ (s)
    Color3 color{0.0f, 0.0f, 0.0f};      // SetColor / SetLightColor（既定 = 黒）
    // ApplyImpulse の速度変化 / SetVelocity の速度 (m/s)。OnCollision では
    // 「求める接触の向き」（対象から見て相手の側へ向く法線。零 = 問わない。
    // 非零なら法線とのなす角 60° 以内のときだけ発火 = 「上から乗ったら」）。
    Vec3d vec{0.0, 5.0, 0.0};
    // 種類ごとの数値: SetFixed(0/1) / SetLightIntensity / GrabPull(倍率) /
    // OnCollision(最小接触力 N、0 = 何でも) / SetVelocity(0 = 上書き, 1 = 加算) /
    // SetMotor(モータの目標値。単位はジョイントの motor と同じ) /
    // SetUiProp(数・整数・真偽の性質の値) / OnTouch(stroke の 1 回ぶんの長さ m) /
    // OnNear(距離 m) / SetVar(書く値) / OnPad(パッドの番号、0 = どれでも)。
    double value = 0.0;
    // ---- UI のノード（nodeIsUi）。性質の名前は文字列のまま持つ（この型のヘッダは ui/ の
    // 性質の表を読まない）。名前と値の確かめは ui::nodePropValue（読込の警告 = SceneDocument と
    // 実行 = Scene が同じ規則で引く）。
    std::string element;  // 要素の名前（空 = トリガーが渡した要素 / OnUiClick は何でも）
    std::string prop;     // SetUiProp: 性質の名前（XML の属性名と同じ。例 "text"）
    // SetUiProp: 文字の欄の値（揃え・アンカー・文字など、value / vec / color に入らない型。
    // 属性の文字列で、性質の表の読み方で読む）。
    std::string text;
};

// OnPad / OnHand がボタンではなくスティックなどの量を見るなら、その pad::Axis。違えば -1。
inline int nodeAxis(const NodeDesc& n) {
    if (n.kind == NodeKind::OnPad) return wizengine::pad::indexOf(wizengine::pad::padAxes(), n.element);
    if (n.kind == NodeKind::OnHand) return wizengine::pad::indexOf(wizengine::pad::handAxes(), n.element);
    return -1;
}

// ---- UI のノードの相手の決め方（唯一の規則）-------------------------------------
// トリガーが UI の文脈（押された Canvas と要素）をアクションへ渡すか。UI のトリガーを足したら
// ここへ 1 行（実行 = Scene と、ノードエディタの「未設定」の印 = /scene の両方がこれで決まる）。
inline bool nodePassesUiContext(NodeKind k) { return k == NodeKind::OnUiClick; }
// UI のトリガーが受け付ける Canvas の番号（-1 = どの Canvas でも。UI の文脈を渡さない種類も
// -1）。実行（Scene::collectUiTriggers の絞り込み）とノードエディタの「未設定」の印
// （uiPropNodeUnset）の両方がこれで決まる。UI のトリガーを足したらここへ 1 行。
inline int uiTriggerCanvas(const NodeDesc& trigger) {
    switch (trigger.kind) {
        case NodeKind::OnUiClick: return trigger.target >= 0 ? trigger.target : -1;
        default: return -1;
    }
}

// トリガーが渡した UI の文脈（-1 = 無し）。
struct UiNodeContext {
    int canvas = -1;   // Canvas の番号
    int element = -1;  // 要素の id
};
// SetUiProp が動かない理由（None = 相手が決まる）。
enum class UiNodeUnset { None, NoProp, NoCanvas, NoElement };
// ブラウザへ送る理由の名前（"prop" / "canvas" / "element"。None は ""）。
inline const char* uiNodeUnsetName(UiNodeUnset u) {
    switch (u) {
        case UiNodeUnset::NoProp: return "prop";
        case UiNodeUnset::NoCanvas: return "canvas";
        case UiNodeUnset::NoElement: return "element";
        case UiNodeUnset::None: break;
    }
    return "";
}
// SetUiProp の相手（唯一の規則）: Canvas は target が 0 以上ならそれ、無ければ文脈の Canvas。
// 要素は名前（element）があればそれ、無ければ文脈の要素（相手の Canvas が文脈の Canvas と同じ
// ときだけ）。決まれば canvas / elementId（名前で指すときは -1）に入れて None。
inline UiNodeUnset uiPropTarget(const NodeDesc& n, const UiNodeContext& ctx, int& canvas,
                                int& elementId) {
    canvas = n.target >= 0 ? n.target : ctx.canvas;
    elementId = (canvas >= 0 && canvas == ctx.canvas) ? ctx.element : -1;
    if (n.prop.empty()) return UiNodeUnset::NoProp;
    if (canvas < 0) return UiNodeUnset::NoCanvas;
    if (n.element.empty() && elementId < 0) return UiNodeUnset::NoElement;
    return UiNodeUnset::None;
}
// SetUiProp の数の欄（value / vec）の入力の守り（壊れた値・極端な値を止めるだけ。性質ごとの
// 範囲は実行時に UI の性質の表の丸めで当てる）。
constexpr double kUiNodeNumberLimit = 1.0e6;
// ノードの文字の欄（text）の上限（バイト）。UI の性質の文字と同じ値（core/SceneLimits.h）。
constexpr std::size_t kMaxNodeTextBytes = kMaxUiTextBytes;

// トリガーの出力からアクションの入力へ 1 本。多対多を許す（1 トリガーで
// 複数アクション、複数トリガーから同じアクション）。
struct WireDesc {
    int from = -1;  // トリガーノードの id
    int to = -1;    // アクションノードの id
};

// ---- イベントアセット -------------------------------------------------------
// ノードとワイヤーをひとまとめにした「スクリプト」。Unity のスクリプト資産と
// 同じ位置づけで、シーンのアセット（文書の <asset><event>）として名前で持ち、
// オブジェクトかワールドに**付ける**ことで初めて動く。1 つのオブジェクトに
// 何本でも付けられ、同じアセットを複数のオブジェクトに付け回せる。
//
//   * ノード id はアセットの中で一意（ワイヤーが id で指すため、削除しても
//     再利用しない）。別のアセットとは番号が重なってよい。
//   * 対象を書かない（target = -1）ノードは「付いている相手」に働く。だから
//     同じアセットを別のオブジェクトに付けると、そのオブジェクトに対して
//     同じことをする。番号を明示すれば今までどおり特定の相手に働く。
//   * 名前はファイル名と同じ流儀（英数字と _ -）に正規化する。XML の
//     参照（<event name="...">）に使うため。
struct EventAssetDesc {
    std::string name;
    std::vector<NodeDesc> nodes;
    std::vector<WireDesc> wires;
    // 共通化したイベント（イベントライブラリ）のファイル。assets/ からの相対
    // パス（ふつうは "events/<名前>.xml"）。空 = このシーン専用（中身は
    // シーンの XML に埋め込む）。共通化したものはシーンの XML には参照
    // （<event name file/>）だけを書き、中身はそのファイルが持つ = 同じ
    // ファイルを参照する全シーンで同じスクリプトになる。
    std::string file;
};

// グラフの上での判定（ノードエディタの「未設定」の印）: 実行ではトリガーごとに別々に発火する
// ので、繋いだトリガーごとにそのトリガーが渡す文脈で uiPropTarget に渡し、**どれか 1 つでも
// 相手が決まれば設定済み**（そのトリガーの発火では動く）。全部だめなら最初のトリガーの理由。
// 文脈を渡すトリガー（nodePassesUiContext）の「押される Canvas」は、そのトリガーが受け付ける
// Canvas（uiTriggerCanvas）があればそれ、どれでも受けるなら、このノードの相手（target、無ければ
// 0）が押されたときとして見る。文脈を渡さないトリガーと、線が 1 本も無いときは文脈無し。
inline UiNodeUnset uiPropNodeUnset(const EventAssetDesc& asset, const NodeDesc& n) {
    auto judge = [&n](const UiNodeContext& ctx) {
        int canvas = -1, elementId = -1;
        return uiPropTarget(n, ctx, canvas, elementId);
    };
    bool wired = false;
    UiNodeUnset first = UiNodeUnset::None;
    for (const auto& w : asset.wires) {
        if (w.to != n.id) continue;
        for (const auto& from : asset.nodes) {
            if (from.id != w.from) continue;
            UiNodeContext ctx;
            if (nodePassesUiContext(from.kind)) {
                const int only = uiTriggerCanvas(from);
                ctx.canvas = only >= 0 ? only : (n.target >= 0 ? n.target : 0);
                ctx.element = 0;  // 押された要素
            }
            const UiNodeUnset got = judge(ctx);
            if (got == UiNodeUnset::None) return got;
            if (!wired) first = got;
            wired = true;
        }
    }
    return wired ? first : judge(UiNodeContext{});
}

// アセット名の正規化（英数字と _ - だけ・64 文字まで）。空になったら不正な
// 名前（呼び出し側で弾く）。シーン名（EditorState::sanitizeSceneName）と
// 同じ規則だが、あちらはファイル名、こちらは文書内の参照名。規則の本体は
// core/SafeName.h。
inline std::string sanitizeEventName(const std::string& name) {
    return sanitizeSafeName(name);
}

// 付け先。オブジェクト番号か、ワールド（シーン全体）。ワールドに付けた
// アセットは「自分」を持たないので、対象を書かないノードはトリガーが渡して
// きた物にだけ働く（既定のマウス操作スクリプトがこれ）。
constexpr int kEventOwnerWorld = -1;

// シミュレート側の設定。ここの値はエディタで編集し、シミュレート開始時に
// PhysicsWorld へ流し込む（実行中の変更も反映される）。
// 積分器（ChTimestepper::Type）。NSC（相補性）の接触と組める 4 つだけ:
//   euler       … EULER_IMPLICIT_LINEARIZED（既定・最速）
//   projected   … EULER_IMPLICIT_PROJECTED（拘束の位置誤差を射影で消す）
//   implicit    … EULER_IMPLICIT（非線形反復。硬いばねに強いが重い）
//   trapezoidal … TRAPEZOIDAL_LINEARIZED（2 次精度）
//   hht         … HHT（2 次精度・数値減衰。FEA・SMC 向け。Core のみ）
//   newmark     … Newmark（同上。Core のみ）
// HHT / Newmark は滑らかな系（SMC・FEA）向け。NSC の接触と組むと硬い
// 接触で跳ねやすいので、ケーブルや SMC と一緒に使う。Multicore は自前の
// ステッパなので、これらを頼まれた文書は Scene が Core へ切り替える。
inline bool integratorNameValid(const std::string& s) {
    return s == "euler" || s == "projected" || s == "implicit" || s == "trapezoidal" ||
           s == "hht" || s == "newmark";
}
inline bool integratorNeedsCore(const std::string& s) {
    return s == "hht" || s == "newmark";
}
// ソルバ（Core バックエンドのみ。Multicore は APGD 固定）:
//   反復（VI）: bb … Barzilai-Borwein（既定）、apgd、psor、jacobi。
//               FEA の剛性行列は扱えない（bb は例外を投げ、他は無視する）
//   剛性 + 接触の VI: admm（内側に直接法。FEA のケーブルがある系の既定）。
//               以前あった pminres は Chrono 10 で無くなった（currentSolverName が
//               admm に読み替える）
//   線形（LS）: minres（反復）、直接法の sparselu / sparseqr（Eigen、Core
//               組み込み）、pardiso（Chrono::PardisoMKL）、mumps（Chrono::MUMPS）
//   線形ソルバは片側拘束（NSC の接触・可動範囲）を解けないので contact="smc"
//   か接触の無い系で使う。NSC のまま頼まれたら bb に戻して警告する。
inline bool solverNameValid(const std::string& s) {
    return s == "bb" || s == "apgd" || s == "psor" || s == "jacobi" || s == "minres" ||
           s == "admm" ||
           s == "sparselu" || s == "sparseqr" || s == "pardiso" || s == "mumps";
}
// 無くなった名前を今の名前に読み替える。pminres は Chrono 10 で消え、Chrono に渡すと
// 黙って minres（片側拘束を解けない線形ソルバ）になるので、同じく剛性と接触を同時に
// 解ける admm にする。
inline std::string currentSolverName(const std::string& s) {
    return s == "pminres" ? "admm" : s;
}
// FEA の剛性行列を扱える VI ソルバ（ケーブルのある NSC の系で使えるもの）。
inline bool solverHandlesStiffness(const std::string& s) {
    return s == "admm" || s == "minres" || s == "sparselu" ||
           s == "sparseqr" || s == "pardiso" || s == "mumps";
}
inline bool solverIsDirect(const std::string& s) {
    return s == "sparselu" || s == "sparseqr" || s == "pardiso" || s == "mumps";
}
// 線形（LS）ソルバ = NSC の接触を解けないもの（直接法 + minres）。
inline bool solverIsLinear(const std::string& s) {
    return solverIsDirect(s) || s == "minres";
}
// Multicore が持たないソルバ（= 頼まれたら Core へ切り替える）。反復の
// bb / apgd / psor / jacobi は Multicore では APGD で代用する（切替不要）。
inline bool solverNeedsCore(const std::string& s) {
    return s == "minres" || s == "admm" || solverIsDirect(s);
}
// 接触の解き方: nsc（相補性 = 硬い接触。既定）/ smc（ペナルティ法 =
// ヤング率で決まる柔らかい接触。粒状体・FEA 向け。Core / Multicore とも可）。
inline bool contactNameValid(const std::string& s) {
    return s == "nsc" || s == "smc";
}
// 2 つの材質から接触の摩擦・反発をどう合成するか（Chrono の
// ChContactMaterialCompositionStrategy）: min（既定）/ average / max。
inline bool combineNameValid(const std::string& s) {
    return s == "min" || s == "average" || s == "max";
}

struct SimSettings {
    double gravity = -9.81;  // m/s^2（Y 成分。斜面・無重力は X / Z と組む）
    double gravityX = 0.0;   // m/s^2（X 成分）
    double gravityZ = 0.0;   // m/s^2（Z 成分）
    // 重力場: "uniform"（上の 3 成分の一様な重力）/ "point"（gravityCenter へ向かう
    // 大きさ gravityStrength m/s^2）/ "linear"（加速度 -gravityStrength x (位置 - gravityCenter)、
    // 1/s^2）。point / linear のあいだ上の一様な重力は掛けない。
    std::string gravityField = "uniform";
    double gravityCenterX = 0.0, gravityCenterY = 0.0, gravityCenterZ = 0.0;  // m
    double gravityStrength = 9.81;
    int hz = 60;             // 物理更新レート
    int substeps = 2;
    int iterations = 60;
    double envelope = 0.002;  // 接触エンベロープ (m)
    double recovery = 0.2;    // めり込み解消速度 (m/s)
    float friction = 0.6f;
    float restitution = 0.0f;
    double linearDamping = 0.15;   // 1/s
    double angularDamping = 0.60;  // 1/s
    // 空気抵抗（MuJoCo の <option density wind> と同じ置き場）。airDensity が 0 なら
    // 掛けない（既定 = 従来どおり）。大気は 1.225 kg/m³。力の式は fluid/AirDrag.h。
    // 速度減衰（linear / angularDamping）とは別の物で、両方効く。車両の車体は
    // <vehicle drag> の CdA でこの密度と風を受ける（形からの抗力・揚力は掛けない）。
    double airDensity = 0.0;  // kg/m³
    double windX = 0.0;       // 風 (m/s、ワールド)
    double windY = 0.0;
    double windZ = 0.0;
    double airDrag = 1.0;     // 抗力係数 Cd の倍率（箱 1.05・球 0.47 に掛ける）
    double airLift = 1.0;     // 板の揚力の倍率（箱・メッシュの面。0 = 無し）
    double airMagnus = 1.0;   // マグヌス効果の倍率（回る球。0 = 無し）
    // 気象条件から密度を出す（airAtmosphere = true のとき airDensity の代わりに使う。
    // 式は fluid/Atmosphere.h = 湿り空気の状態方程式 + 標準大気の気圧の式）。
    bool airAtmosphere = false;
    double airTemperature = 15.0;    // 気温 ℃
    double airHumidity = 0.0;        // 相対湿度 %
    double airPressure = 101325.0;   // 海面気圧 Pa（天気予報の気圧）
    double airAltitude = 0.0;        // 標高 m（気圧を下げる）
    bool sleeping = true;
    std::string integrator = "euler";  // 上の integratorNameValid
    std::string solver = "bb";         // 上の solverNameValid（Core のみ）
    std::string combine = "min";       // 上の combineNameValid
    std::string contact = "nsc";       // 上の contactNameValid
    // SMC の材質の既定（<geom young poisson> が -1 のボディに使う）。
    double young = 2.0e7;    // Pa（ゴム〜木の中間。剛い物ほど小さな dt が要る）
    double poisson = 0.3;
    // モーダル解析: シミュレート開始時に系の固有振動数をこの本数だけ求める
    // （0 = しない）。Chrono::Modal モジュールと Core バックエンドが要る。
    int modal = 0;
};

// ---- ケーブル（FEA）--------------------------------------------------------
// Chrono の FEA モジュール（ANCF ケーブル要素）で作るロープ・ワイヤ。
// 2 点の間に segments 本の梁要素を直線に並べ、端を物か地面に留める。
// 剛体ではないので GameObject ではなく Scene のケーブル一覧が持つ（ジョイント
// と同じく「シミュレート開始で作り、停止で捨てる」）。Multicore は FEA を
// 扱えないので、ケーブルのある文書は Scene が Core へ切り替える。
//   bodyA / bodyB … 端を留める相手。オブジェクト番号、-1 = 地面（固定点）、
//                   -2 = 何にも留めない（自由端）
//   anchorA / anchorB … 端の位置（ワールド座標）。留め先の物とはこの点で
//                   拘束される（ChLinkNodeFrame）
//   segments … 要素数（2〜64）。diameter … 直径 (m)。density … kg/m^3。
//   young … ヤング率 (Pa)。1e7 で柔らかいロープ、1e9 で鋼線に近い。
//   damping … Rayleigh 減衰（0.001〜0.1）。collide … 節点の球で接触するか。
struct CableDesc {
    std::string name;
    int bodyA = -1;
    int bodyB = -1;
    Vec3d anchorA{0.0, 2.0, 0.0};
    Vec3d anchorB{1.0, 2.0, 0.0};
    int segments = 16;
    double diameter = 0.02;
    double density = 1000.0;
    double young = 1.0e7;
    double damping = 0.01;
    bool collide = true;
    Color3 color{0.85f, 0.75f, 0.45f};
};
constexpr int kCableFreeEnd = -2;
// 有限でない値（NaN と ±∞）は既定値（CableDesc の初期値）。
inline CableDesc clampCable(CableDesc c) {
    const CableDesc d;
    const auto cl = clampOrFallback;
    if (c.segments < 2) c.segments = 2;
    if (c.segments > 64) c.segments = 64;
    c.diameter = cl(c.diameter, 0.001, 1.0, d.diameter);
    c.density = cl(c.density, 1.0, 20000.0, d.density);
    c.young = cl(c.young, 1.0e4, 1.0e12, d.young);
    c.damping = cl(c.damping, 0.0, 1.0, d.damping);
    if (c.bodyA < kCableFreeEnd) c.bodyA = -1;
    if (c.bodyB < kCableFreeEnd) c.bodyB = -1;
    return c;
}

// ---- パーティクルのエミッタ（見た目だけの粒子を出す口）---------------------
// 物理には何も返さない飾り（炎・火花・煙）。粒子は付け先（body、-1 = ワールド）の
// ローカルの範囲で生まれ、その瞬間の付け先の速度（inherit 倍）にばらつき
// （speed）を足した速度で飛び、life 秒かけて size → size × grow に広がりながら
// color → color2 へ変わって消える。出す量は rate（粒子 / 秒）で、制御器の
// アクチュエータ emitter:<名前>.rate が書けばそのステップはその値が勝つ
// （燃焼の式が「燃えている間だけ」出す、など）。描画は加算合成（光って見える）。
// 範囲はローカル +Y を軸にした円柱（pos を底面の中心に、半径 radius・高さ
// height）、height = 0 なら半径 radius の球。light > 0 なら範囲の中心に点光源を
// 置き、明るさを「生きている粒子の量」に合わせて揺らす（周りの部品を照らす）。
// 文書では <worldbody> の <emitter>。
struct EmitterDesc {
    std::string name;
    int body = -1;                      // 付け先のオブジェクト番号（-1 = ワールド）
    Vec3d position{0.0, 0.0, 0.0};      // 付け先のローカル
    Vec3d rotation{0.0, 0.0, 0.0};      // オイラー角（度）
    double radius = 0.02;               // m
    double height = 0.0;                // m（0 = 球）
    double rate = 0.0;                  // 粒子 / 秒（制御器が書けばそちらが勝つ）
    double life = 0.05;                 // 寿命 (s、シミュレーションの時間)
    double size = 0.01;                 // 生まれたときの大きさ（直径 m）
    double grow = 3.0;                  // 消えるときの大きさの倍率
    double speed = 0.3;                 // ばらつきの速さ (m/s)
    double inherit = 1.0;               // 付け先の速度を受け継ぐ割合
    Color3 color{1.0f, 0.85f, 0.5f};    // 生まれたとき（リニア）
    Color3 color2{0.9f, 0.18f, 0.03f};  // 消えるとき
    double intensity = 4.0;             // 色の倍率（1 を超えると光って見える）
    double light = 0.0;                 // 点光源の最大の明るさ (lm、0 = 無し)
    double lightRange = 0.3;            // 点光源の届く距離 (m)
    int max = 256;                      // 同時に生きている粒子の上限
};
// 有限でない値（NaN と ±∞）は既定値（EmitterDesc の初期値）。
inline EmitterDesc clampEmitter(EmitterDesc e) {
    const EmitterDesc d;
    const auto cl = clampOrFallback;
    e.radius = cl(e.radius, 0.0, 10.0, d.radius);
    e.height = cl(e.height, 0.0, 10.0, d.height);
    e.rate = cl(e.rate, 0.0, 1.0e6, d.rate);
    e.life = cl(e.life, 0.001, 30.0, d.life);
    e.size = cl(e.size, 0.0001, 10.0, d.size);
    e.grow = cl(e.grow, 0.0, 100.0, d.grow);
    e.speed = cl(e.speed, 0.0, 1000.0, d.speed);
    e.inherit = cl(e.inherit, 0.0, 1.0, d.inherit);
    e.intensity = cl(e.intensity, 0.0, 1000.0, d.intensity);
    e.light = cl(e.light, 0.0, 1.0e7, d.light);
    e.lightRange = cl(e.lightRange, 0.01, 100.0, d.lightRange);
    if (e.max < 1) e.max = 1;
    if (e.max > 4096) e.max = 4096;
    if (e.body < -1) e.body = -1;
    return e;
}

// ---- JSON 変換 ------------------------------------------------------------
// nlohmann の ADL 版（to_json/from_json）ではなく明示的な関数にしてある。
// 「どのキーが出るか」がそのまま保存フォーマットとブラウザ API になるので、
// 一箇所で読めるほうがよい。

// 型を信じない取り出し（jsonNumber / jsonInt / jsonString / stringList）は core/Json.h。

inline nlohmann::json toJson(const Vec3d& v) {
    return nlohmann::json{{"x", v.x}, {"y", v.y}, {"z", v.z}};
}
inline Vec3d vec3FromJson(const nlohmann::json& j, const Vec3d& fallback) {
    if (!j.is_object()) return fallback;
    Vec3d v;
    v.x = jsonNumber(j, "x", fallback.x);
    v.y = jsonNumber(j, "y", fallback.y);
    v.z = jsonNumber(j, "z", fallback.z);
    return v;
}

// 色は UI 側の <input type="color"> に合わせて "#rrggbb"。sRGB ではなく
// リニア値をそのまま 0-255 に写す（マテリアルがリニアを受け取るため）。
inline std::string colorToHex(const Color3& c) {
    auto ch = [](float v) {
        const int i = int(v * 255.0f + 0.5f);
        return i < 0 ? 0 : (i > 255 ? 255 : i);
    };
    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", ch(c.r), ch(c.g), ch(c.b));
    return std::string(buf);
}
// 読み方は core/HexColor.h の parseHexColor（形が違えば fallback）。
inline Color3 colorFromHex(const std::string& hex, const Color3& fallback) {
    float rgb[3];
    if (!parseHexColor(hex, rgb)) return fallback;
    Color3 c;
    c.r = rgb[0];
    c.g = rgb[1];
    c.b = rgb[2];
    return c;
}

inline nlohmann::json toJson(const MeshAssetDesc& m) {
    nlohmann::json j;
    j["name"] = m.name;
    j["file"] = m.file;
    j["scale"] = m.scale;
    return j;
}

// ソフトボディの設定。enabled = BodyDesc::hasSoft をここに同居させる
// （ブラウザの Inspector は 1 節でまとめて送るため）。
inline nlohmann::json toJson(const SoftDesc& s, bool enabled) {
    nlohmann::json j;
    j["enabled"] = enabled;
    j["res"] = s.resolution;
    j["stiffness"] = s.stiffness;
    j["damping"] = s.damping;
    j["shear"] = s.shear;
    j["bend"] = s.bend;
    j["iterations"] = s.iterations;
    if (s.isTetra()) {
        j["type"] = "tetra";
        j["vertices"] = s.tetVertices;
        j["tets"] = s.tets;
        j["young"] = s.young;
        j["poisson"] = s.poisson;
        j["density"] = s.density;
        j["dampingtime"] = s.dampingTime;
    }
    return j;
}
// 送られてきたキーだけ上書き（部分更新）。enabled は呼び出し側が受け取る。
inline SoftDesc softFromJson(const nlohmann::json& j, const SoftDesc& base) {
    SoftDesc s = base;
    if (!j.is_object()) return s;
    s.resolution = jsonInt(j, "res", s.resolution);
    s.stiffness = jsonNumber(j, "stiffness", s.stiffness);
    s.damping = jsonNumber(j, "damping", s.damping);
    s.shear = jsonNumber(j, "shear", s.shear);
    s.bend = jsonNumber(j, "bend", s.bend);
    s.iterations = jsonInt(j, "iterations", s.iterations);
    // 四面体（v46）: 頂点・四面体の配列は送られてきたときだけ丸ごと替える。
    const auto vit = j.find("vertices");
    const auto tit = j.find("tets");
    if (vit != j.end() && vit->is_array() && tit != j.end() && tit->is_array()) {
        s.tetVertices.clear();
        s.tets.clear();
        for (const auto& v : *vit) s.tetVertices.push_back(v.is_number() ? v.get<double>() : 0.0);
        for (const auto& t : *tit) s.tets.push_back(t.is_number_integer() ? t.get<int>() : -1);
    }
    s.young = jsonNumber(j, "young", s.young);
    s.poisson = jsonNumber(j, "poisson", s.poisson);
    s.density = jsonNumber(j, "density", s.density);
    s.dampingTime = jsonNumber(j, "dampingtime", s.dampingTime);
    return clampSoft(s);
}

// 材質（PBR）。キーは XML の属性名と同じ。ブラウザの Inspector と
// <geom> / <part> の両方がこの名前を使う。
inline nlohmann::json toJson(const MaterialDesc& m) {
    nlohmann::json j;
    j["roughness"] = m.roughness;
    j["metallic"] = m.metallic;
    j["reflectance"] = m.reflectance;
    j["clearcoat"] = m.clearCoat;
    j["clearcoatRoughness"] = m.clearCoatRoughness;
    j["emissive"] = m.emissive;
    return j;
}

// 送られてきたキーだけ上書き（部分更新）。
inline MaterialDesc materialFromJson(const nlohmann::json& j,
                                     const MaterialDesc& base) {
    MaterialDesc m = base;
    if (!j.is_object()) return m;
    m.roughness = jsonNumber(j, "roughness", m.roughness);
    m.metallic = jsonNumber(j, "metallic", m.metallic);
    m.reflectance = jsonNumber(j, "reflectance", m.reflectance);
    m.clearCoat = jsonNumber(j, "clearcoat", m.clearCoat);
    m.clearCoatRoughness =
        jsonNumber(j, "clearcoatRoughness", m.clearCoatRoughness);
    m.emissive = jsonNumber(j, "emissive", m.emissive);
    return clampMaterial(m);
}

inline nlohmann::json toJson(const BodyDesc& b) {
    nlohmann::json j;
    j["name"] = b.name;
    j["shape"] = shapeName(b.shape);
    if (b.shape == ShapeKind::Model) j["mesh"] = b.mesh;
    j["collision"] = shapeName(b.collision);
    j["size"] = toJson(b.size);
    j["position"] = toJson(b.position);
    j["rotation"] = toJson(b.rotation);
    j["mass"] = b.mass;
    const auto& st = b.strength;
    if (st.valid()) j["strength"] = {{"grade", st.grade}, {"load", st.load},
        {"yieldMPa", st.yieldMPa}, {"areaMM2", st.areaMM2}, {"modulusMM3", st.modulusMM3}};
    j["fixed"] = b.fixed;
    j["kinematic"] = b.kinematic;
    if (!b.release.empty()) j["release"] = b.release;
    j["enabled"] = b.enabled;
    j["grabbable"] = b.grabbable;
    j["hullParts"] = b.hullParts;
    j["color"] = colorToHex(b.color);
    j["material"] = toJson(b.material);  // 材質（PBR）
    j["events"] = b.events;  // 付いているイベントアセット名
    j["vehicle"] = b.hasVehicle;  // 車輪があるか（中身の編集は Inspector と XML で）
    j["prefab"] = b.prefab;
    j["soft"] = toJson(b.soft, b.hasSoft);  // ソフトボディ（Inspector で編集）
    j["nodebeam"] = b.nodebeam;  // ノード＆ビーム構造の資産の名前（空 = 無し）
    // 接触の物性・衝突レイヤ・重力・初速（Inspector の「物性」節）。
    j["surface"] = {{"friction", b.surface.friction},
                    {"restitution", b.surface.restitution},
                    {"rolling", b.surface.rolling},
                    {"cohesion", b.surface.cohesion},
                    {"cohesionDist", b.surface.cohesionDist},
                    {"young", b.surface.young},
                    {"poisson", b.surface.poisson},
                    {"velocity", toJson(b.surface.velocity)},
                    {"frictionModel", b.surface.frictionModel},
                    {"frictionSolve", b.surface.frictionSolve},
                    {"frictionNormal", b.surface.frictionNormal},
                    {"frictionDir", toJson(b.surface.frictionDir)},
                    {"friction2", b.surface.friction2},
                    {"slipVisc", b.surface.slipVisc},
                    {"slipVisc2", b.surface.slipVisc2},
                    {"contactReduce", b.surface.contactReduce}};
    if (!b.surface.path.empty()) {
        nlohmann::json pts = nlohmann::json::array();
        for (const auto& p : b.surface.path) pts.push_back(toJson(p));
        j["surface"]["path"] = pts;
        j["surface"]["pathSpeed"] = b.surface.pathSpeed;
    }
    if (surfaceHasSpin(b.surface)) {
        j["surface"]["spin"] = toJson(b.surface.spin);
        j["surface"]["spinCenter"] = toJson(b.surface.spinCenter);
        j["surface"]["spinRadius"] = b.surface.spinRadius;
    }
    j["layer"] = b.layer;
    j["nocollide"] = b.nocollide;
    j["gravity"] = b.gravity;
    j["velocity"] = toJson(b.velocity);
    j["angularVelocity"] = toJson(b.angularVelocity);
    j["force"] = toJson(b.force);
    j["torque"] = toJson(b.torque);
    j["inertia"] = toJson(b.inertia);
    j["com"] = toJson(b.com);
    return j;
}

inline SurfaceDesc surfaceFromJson(const nlohmann::json& j, const SurfaceDesc& base) {
    SurfaceDesc s = base;
    if (!j.is_object()) return s;
    s.friction = float(jsonNumber(j, "friction", s.friction));
    s.restitution = float(jsonNumber(j, "restitution", s.restitution));
    s.rolling = float(jsonNumber(j, "rolling", s.rolling));
    s.cohesion = float(jsonNumber(j, "cohesion", s.cohesion));
    s.cohesionDist = float(jsonNumber(j, "cohesionDist", s.cohesionDist));
    s.young = float(jsonNumber(j, "young", s.young));
    s.poisson = float(jsonNumber(j, "poisson", s.poisson));
    s.velocity = vec3FromJson(j.value("velocity", nlohmann::json()), s.velocity);
    if (j.contains("path") && j["path"].is_array()) {
        s.path.clear();
        for (const auto& p : j["path"]) s.path.push_back(vec3FromJson(p, Vec3d{}));
    }
    s.pathSpeed = jsonNumber(j, "pathSpeed", s.pathSpeed);
    s.spin = vec3FromJson(j.value("spin", nlohmann::json()), s.spin);
    s.spinCenter = vec3FromJson(j.value("spinCenter", nlohmann::json()), s.spinCenter);
    s.spinRadius = jsonNumber(j, "spinRadius", s.spinRadius);
    s.frictionModel = int(jsonNumber(j, "frictionModel", s.frictionModel));
    s.frictionSolve = int(jsonNumber(j, "frictionSolve", s.frictionSolve));
    s.frictionNormal = float(jsonNumber(j, "frictionNormal", s.frictionNormal));
    s.frictionDir = vec3FromJson(j.value("frictionDir", nlohmann::json()), s.frictionDir);
    s.friction2 = float(jsonNumber(j, "friction2", s.friction2));
    s.slipVisc = float(jsonNumber(j, "slipVisc", s.slipVisc));
    s.slipVisc2 = float(jsonNumber(j, "slipVisc2", s.slipVisc2));
    s.contactReduce = int(jsonNumber(j, "contactReduce", s.contactReduce));
    return clampSurface(s);
}

inline BodyDesc bodyFromJson(const nlohmann::json& j, const BodyDesc& base) {
    BodyDesc b = base;
    if (!j.is_object()) return b;
    if (j.contains("name") && j["name"].is_string()) b.name = j["name"];
    if (j.contains("shape") && j["shape"].is_string()) {
        b.shape = shapeFromName(j["shape"], b.shape);
        // collision の指定が無いときは見た目に合わせる（エディタで置いた物は
        // 常にこれ。分けて持つのは既存シーンの都合だけなので）。
        if (!j.contains("collision")) b.collision = b.shape;
    }
    if (j.contains("collision") && j["collision"].is_string()) {
        b.collision = shapeFromName(j["collision"], b.collision);
    }
    if (j.contains("mesh") && j["mesh"].is_string()) b.mesh = j["mesh"];
    b.size = vec3FromJson(j.value("size", nlohmann::json()), b.size);
    b.position = vec3FromJson(j.value("position", nlohmann::json()), b.position);
    b.rotation = vec3FromJson(j.value("rotation", nlohmann::json()), b.rotation);
    b.mass = j.value("mass", b.mass);
    if (j.contains("strength")) {
        const auto& v = j["strength"];
        if (v.is_null()) b.strength = {};
        else if (v.is_object()) {
            StrengthDesc st{jsonString(v, "grade", ""), jsonString(v, "load", ""),
                jsonNumber(v, "yieldMPa", 0.0), jsonNumber(v, "areaMM2", 0.0),
                jsonNumber(v, "modulusMM3", 0.0)};
            if (st.valid()) b.strength = st;
        }
    }
    b.fixed = j.value("fixed", b.fixed);
    b.kinematic = j.value("kinematic", b.kinematic);
    if (j.contains("release") && j["release"].is_string()) b.release = j["release"].get<std::string>();
    b.enabled = j.value("enabled", b.enabled);
    b.grabbable = jsonBool(j, "grabbable", b.grabbable);
    b.hullParts = j.value("hullParts", b.hullParts);
    if (j.contains("color") && j["color"].is_string()) {
        b.color = colorFromHex(j["color"], b.color);
    }
    if (j.contains("material")) {
        b.material = materialFromJson(j["material"], b.material);
    }
    // 付けるプレハブ（名前）。置いた時点で付ける用途（プレハブのタイルで置く geom の無い物）。
    if (j.contains("prefab") && j["prefab"].is_string()) {
        b.prefab = sanitizeEventName(j["prefab"].get<std::string>());
    }
    // イベントアセットの付け外しは専用のコマンド（edit.event.attach /
    // detach）で行うので、ここでは配列がまるごと来たときだけ受ける。
    if (j.contains("events") && j["events"].is_array()) {
        b.events = stringList(j["events"]);
    }
    // ソフトボディ。`"soft": true` の短縮形（有効化だけ）も受ける。
    if (j.contains("soft")) {
        const nlohmann::json& s = j["soft"];
        if (s.is_boolean()) {
            b.hasSoft = s.get<bool>();
        } else if (s.is_object()) {
            const auto en = s.find("enabled");
            if (en != s.end() && en->is_boolean()) b.hasSoft = en->get<bool>();
            b.soft = softFromJson(s, b.soft);
        }
    }
    // ノード＆ビーム構造の資産の名前（空 = 外す）。
    if (j.contains("nodebeam") && j["nodebeam"].is_string()) {
        b.nodebeam = sanitizeEventName(j["nodebeam"].get<std::string>());
    }
    if (j.contains("surface")) b.surface = surfaceFromJson(j["surface"], b.surface);
    b.layer = jsonInt(j, "layer", b.layer);
    if (j.contains("nocollide") && j["nocollide"].is_array()) {
        b.nocollide.clear();
        for (const auto& v : j["nocollide"]) {
            if (v.is_number_integer()) b.nocollide.push_back(v.get<int>());
        }
    }
    if (j.contains("gravity") && j["gravity"].is_boolean()) b.gravity = j["gravity"];
    b.velocity = vec3FromJson(j.value("velocity", nlohmann::json()), b.velocity);
    b.angularVelocity =
        vec3FromJson(j.value("angularVelocity", nlohmann::json()), b.angularVelocity);
    b.force = vec3FromJson(j.value("force", nlohmann::json()), b.force);
    b.torque = vec3FromJson(j.value("torque", nlohmann::json()), b.torque);
    b.inertia = vec3FromJson(j.value("inertia", nlohmann::json()), b.inertia);
    b.com = vec3FromJson(j.value("com", nlohmann::json()), b.com);
    return b;
}

inline nlohmann::json toJson(const JointDesc& jt) {
    nlohmann::json j;
    j["name"] = jt.name;
    j["kind"] = jointName(jt.kind);
    j["a"] = jt.bodyA;
    j["b"] = jt.bodyB;
    j["anchor"] = toJson(jt.anchor);
    j["axis"] = toJson(jt.axis);
    j["distance"] = jt.distance;
    j["limited"] = jt.limited;
    j["limitLo"] = jt.limitLo;
    j["limitHi"] = jt.limitHi;
    j["motor"] = motorModeName(jt.motor);
    j["motorTarget"] = jt.motorTarget;
    j["motorTarget2"] = jt.motorTarget2;
    j["motorMaxForce"] = jt.motorMaxForce;
    j["motorCompliance"] = jt.motorCompliance;
    j["solve"] = jt.solve;
    if (jt.capture) j["capture"] = true;
    j["stiffness"] = jt.stiffness;
    j["damping"] = jt.damping;
    j["breakForce"] = jt.breakForce;
    j["breakLateral"] = jt.breakLateral;
    j["enabled"] = jt.enabled;
    if (!jt.release.empty()) j["release"] = jt.release;
    j["ratio"] = jt.ratio;
    j["epicyclic"] = jt.epicyclic;
    j["pitch"] = jt.pitch;
    j["anchor2"] = toJson(jt.anchor2);
    j["axis2"] = toJson(jt.axis2);
    j["rotStiffness"] = jt.rotStiffness;
    j["rotDamping"] = jt.rotDamping;
    j["linCompliance"] = jt.linCompliance;
    j["rotCompliance"] = jt.rotCompliance;
    j["linComplianceAxial"] = jt.linComplianceAxial;
    j["rotComplianceAxial"] = jt.rotComplianceAxial;
    j["complianceDamping"] = jt.complianceDamping;
    j["linSlack"] = jt.linSlack;
    j["rotSlack"] = jt.rotSlack;
    j["coneAngle1"] = jt.coneAngle1;
    j["coneAngle2"] = jt.coneAngle2;
    j["friction"] = jt.friction;
    j["coneFriction"] = jt.coneFriction;
    if (!jt.points.empty()) {
        nlohmann::json pts = nlohmann::json::array();
        for (const auto& p : jt.points) pts.push_back(toJson(p));
        j["points"] = pts;
    }
    j["tension"] = jt.tension;
    j["twistLocked"] = jt.twistLocked;
    if (!jt.via.empty()) j["via"] = jt.via;
    return j;
}

inline JointDesc jointFromJson(const nlohmann::json& j, const JointDesc& base) {
    JointDesc jt = base;
    if (!j.is_object()) return jt;
    if (j.contains("name") && j["name"].is_string()) jt.name = j["name"];
    if (j.contains("kind") && j["kind"].is_string()) {
        jt.kind = jointFromName(j["kind"], jt.kind);
    }
    jt.bodyA = j.value("a", jt.bodyA);
    jt.bodyB = j.value("b", jt.bodyB);
    jt.anchor = vec3FromJson(j.value("anchor", nlohmann::json()), jt.anchor);
    jt.axis = vec3FromJson(j.value("axis", nlohmann::json()), jt.axis);
    jt.distance = jsonNumber(j, "distance", jt.distance);
    if (j.contains("limited") && j["limited"].is_boolean()) jt.limited = j["limited"];
    jt.limitLo = jsonNumber(j, "limitLo", jt.limitLo);
    jt.limitHi = jsonNumber(j, "limitHi", jt.limitHi);
    if (j.contains("motor") && j["motor"].is_string()) {
        jt.motor = motorModeFromName(j["motor"], jt.motor);
    }
    jt.motorTarget = jsonNumber(j, "motorTarget", jt.motorTarget);
    jt.motorTarget2 = jsonNumber(j, "motorTarget2", jt.motorTarget2);
    jt.motorMaxForce = jsonNumber(j, "motorMaxForce", jt.motorMaxForce);
    jt.motorCompliance = jsonNumber(j, "motorCompliance", jt.motorCompliance);
    jt.solve = jsonInt(j, "solve", jt.solve);
    if (j.contains("capture") && j["capture"].is_boolean()) jt.capture = j["capture"];
    jt.stiffness = jsonNumber(j, "stiffness", jt.stiffness);
    jt.damping = jsonNumber(j, "damping", jt.damping);
    jt.breakForce = jsonNumber(j, "breakForce", jt.breakForce);
    if (j.contains("breakLateral") && j["breakLateral"].is_boolean()) jt.breakLateral = j["breakLateral"];
    if (j.contains("enabled") && j["enabled"].is_boolean()) jt.enabled = j["enabled"];
    if (j.contains("release") && j["release"].is_string()) jt.release = j["release"].get<std::string>();
    jt.ratio = jsonNumber(j, "ratio", jt.ratio);
    if (j.contains("epicyclic") && j["epicyclic"].is_boolean()) jt.epicyclic = j["epicyclic"];
    jt.pitch = jsonNumber(j, "pitch", jt.pitch);
    jt.anchor2 = vec3FromJson(j.value("anchor2", nlohmann::json()), jt.anchor2);
    jt.axis2 = vec3FromJson(j.value("axis2", nlohmann::json()), jt.axis2);
    jt.rotStiffness = jsonNumber(j, "rotStiffness", jt.rotStiffness);
    jt.rotDamping = jsonNumber(j, "rotDamping", jt.rotDamping);
    jt.linCompliance = jsonNumber(j, "linCompliance", jt.linCompliance);
    jt.rotCompliance = jsonNumber(j, "rotCompliance", jt.rotCompliance);
    jt.linComplianceAxial = jsonNumber(j, "linComplianceAxial", jt.linComplianceAxial);
    jt.rotComplianceAxial = jsonNumber(j, "rotComplianceAxial", jt.rotComplianceAxial);
    jt.complianceDamping = jsonNumber(j, "complianceDamping", jt.complianceDamping);
    jt.linSlack = jsonNumber(j, "linSlack", jt.linSlack);
    jt.rotSlack = jsonNumber(j, "rotSlack", jt.rotSlack);
    jt.coneAngle1 = jsonNumber(j, "coneAngle1", jt.coneAngle1);
    jt.coneAngle2 = jsonNumber(j, "coneAngle2", jt.coneAngle2);
    jt.friction = jsonNumber(j, "friction", jt.friction);
    jt.coneFriction = jsonNumber(j, "coneFriction", jt.coneFriction);
    if (j.contains("points") && j["points"].is_array()) {
        jt.points.clear();
        for (const auto& p : j["points"]) jt.points.push_back(vec3FromJson(p, Vec3d{}));
    }
    jt.tension = jsonNumber(j, "tension", jt.tension);
    if (j.contains("twistLocked") && j["twistLocked"].is_boolean()) jt.twistLocked = j["twistLocked"];
    if (j.contains("via") && j["via"].is_array()) {
        jt.via.clear();
        for (const auto& o : j["via"]) jt.via.push_back(o.is_number_integer() ? o.get<int>() : 0);
    }
    return clampJoint(jt);
}

inline nlohmann::json toJson(const CableDesc& c) {
    nlohmann::json j;
    j["name"] = c.name;
    j["a"] = c.bodyA;
    j["b"] = c.bodyB;
    j["anchorA"] = toJson(c.anchorA);
    j["anchorB"] = toJson(c.anchorB);
    j["segments"] = c.segments;
    j["diameter"] = c.diameter;
    j["density"] = c.density;
    j["young"] = c.young;
    j["damping"] = c.damping;
    j["collide"] = c.collide;
    j["color"] = colorToHex(c.color);
    return j;
}
inline nlohmann::json toJson(const EmitterDesc& e) {
    nlohmann::json j;
    j["name"] = e.name;
    j["body"] = e.body;
    j["pos"] = toJson(e.position);
    j["rot"] = toJson(e.rotation);
    j["radius"] = e.radius;
    j["height"] = e.height;
    j["rate"] = e.rate;
    j["life"] = e.life;
    j["size"] = e.size;
    j["grow"] = e.grow;
    j["speed"] = e.speed;
    j["inherit"] = e.inherit;
    j["color"] = colorToHex(e.color);
    j["color2"] = colorToHex(e.color2);
    j["intensity"] = e.intensity;
    j["light"] = e.light;
    j["lightRange"] = e.lightRange;
    j["max"] = e.max;
    return j;
}
inline CableDesc cableFromJson(const nlohmann::json& j, const CableDesc& base) {
    CableDesc c = base;
    if (!j.is_object()) return c;
    if (j.contains("name") && j["name"].is_string()) c.name = j["name"];
    c.bodyA = jsonInt(j, "a", c.bodyA);
    c.bodyB = jsonInt(j, "b", c.bodyB);
    c.anchorA = vec3FromJson(j.value("anchorA", nlohmann::json()), c.anchorA);
    c.anchorB = vec3FromJson(j.value("anchorB", nlohmann::json()), c.anchorB);
    c.segments = jsonInt(j, "segments", c.segments);
    c.diameter = jsonNumber(j, "diameter", c.diameter);
    c.density = jsonNumber(j, "density", c.density);
    c.young = jsonNumber(j, "young", c.young);
    c.damping = jsonNumber(j, "damping", c.damping);
    if (j.contains("collide") && j["collide"].is_boolean()) c.collide = j["collide"];
    if (j.contains("color") && j["color"].is_string()) {
        c.color = colorFromHex(j["color"], c.color);
    }
    return clampCable(c);
}

inline nlohmann::json toJson(const LightDesc& l) {
    nlohmann::json j;
    j["name"] = l.name;
    j["kind"] = lightKindName(l.kind);
    j["position"] = toJson(l.position);
    j["rotation"] = toJson(l.rotation);
    j["color"] = colorToHex(l.color);
    j["intensity"] = l.intensity;
    j["falloff"] = l.falloff;
    j["spotInnerDeg"] = l.spotInnerDeg;
    j["spotOuterDeg"] = l.spotOuterDeg;
    j["shadows"] = l.shadows;
    return j;
}

inline LightDesc lightFromJson(const nlohmann::json& j, const LightDesc& base) {
    LightDesc l = base;
    if (!j.is_object()) return l;
    if (j.contains("name") && j["name"].is_string()) l.name = j["name"];
    if (j.contains("kind") && j["kind"].is_string()) {
        l.kind = lightKindFromName(j["kind"], l.kind);
    }
    l.position = vec3FromJson(j.value("position", nlohmann::json()), l.position);
    l.rotation = vec3FromJson(j.value("rotation", nlohmann::json()), l.rotation);
    if (j.contains("color") && j["color"].is_string()) {
        l.color = colorFromHex(j["color"], l.color);
    }
    l.intensity = j.value("intensity", l.intensity);
    l.falloff = j.value("falloff", l.falloff);
    l.spotInnerDeg = j.value("spotInnerDeg", l.spotInnerDeg);
    l.spotOuterDeg = j.value("spotOuterDeg", l.spotOuterDeg);
    l.shadows = j.value("shadows", l.shadows);
    return l;
}

inline nlohmann::json toJson(const CameraPose& c) {
    nlohmann::json j;
    j["azimuth"] = c.azimuth;
    j["elevation"] = c.elevation;
    j["radius"] = c.radius;
    j["target"] = toJson(c.target);
    j["active"] = c.active;
    if (c.xr) {
        nlohmann::json x = xr::toJson(c.rig);
        x["pos"] = toJson(c.xrPos);
        x["yaw"] = c.xrYaw;
        x["body"] = c.xrBody;
        j["xr"] = x;
    }
    return j;
}

inline CameraPose cameraPoseFromJson(const nlohmann::json& j,
                                     const CameraPose& base) {
    CameraPose c = base;
    if (!j.is_object()) return c;
    c.azimuth = j.value("azimuth", c.azimuth);
    c.elevation = j.value("elevation", c.elevation);
    c.radius = j.value("radius", c.radius);
    c.target = vec3FromJson(j.value("target", nlohmann::json()), c.target);
    c.active = j.value("active", c.active);
    const auto xit = j.find("xr");
    if (xit != j.end() && xit->is_object()) {
        c.xr = true;
        c.rig = xr::rigFromJson(*xit, c.rig);
        c.xrPos = vec3FromJson(xit->value("pos", nlohmann::json()), c.xrPos);
        c.xrYaw = jsonNumber(*xit, "yaw", c.xrYaw);
        c.xrBody = jsonInt(*xit, "body", c.xrBody);
    }
    return c;
}

inline nlohmann::json toJson(const NodeDesc& n) {
    nlohmann::json j;
    j["id"] = n.id;
    j["kind"] = nodeKindName(n.kind);
    j["x"] = n.x;
    j["y"] = n.y;
    j["target"] = n.target;
    j["other"] = n.other;
    j["seconds"] = n.seconds;
    j["color"] = colorToHex(n.color);
    j["vec"] = toJson(n.vec);
    j["value"] = n.value;
    j["element"] = n.element;
    j["prop"] = n.prop;
    j["text"] = n.text;
    return j;
}

inline NodeDesc nodeFromJson(const nlohmann::json& j, const NodeDesc& base) {
    NodeDesc n = base;
    if (!j.is_object()) return n;
    n.id = jsonInt(j, "id", n.id);
    if (j.contains("kind") && j["kind"].is_string()) {
        n.kind = nodeKindFromName(j["kind"], n.kind);
    }
    n.x = jsonNumber(j, "x", n.x);
    n.y = jsonNumber(j, "y", n.y);
    n.target = jsonInt(j, "target", n.target);
    n.other = jsonInt(j, "other", n.other);
    n.seconds = jsonNumber(j, "seconds", n.seconds);
    if (j.contains("color") && j["color"].is_string()) {
        n.color = colorFromHex(j["color"], n.color);
    }
    n.vec = vec3FromJson(j.value("vec", nlohmann::json()), n.vec);
    n.value = jsonNumber(j, "value", n.value);
    n.element = jsonString(j, "element", n.element);
    n.prop = jsonString(j, "prop", n.prop);
    n.text = jsonString(j, "text", n.text);
    return n;
}

inline nlohmann::json toJson(const WireDesc& w) {
    return nlohmann::json{{"from", w.from}, {"to", w.to}};
}

// イベントアセット 1 個ぶん。ブラウザはこれを受けてノードエディタを描く
// （発火回数 fired は Scene が実行時に足す）。
inline nlohmann::json toJson(const EventAssetDesc& a) {
    nlohmann::json j;
    j["name"] = a.name;
    j["file"] = a.file;  // 空 = このシーン専用
    j["nodes"] = nlohmann::json::array();
    for (const auto& n : a.nodes) j["nodes"].push_back(toJson(n));
    j["wires"] = nlohmann::json::array();
    for (const auto& w : a.wires) j["wires"].push_back(toJson(w));
    return j;
}

inline WireDesc wireFromJson(const nlohmann::json& j, const WireDesc& base) {
    WireDesc w = base;
    if (!j.is_object()) return w;
    w.from = jsonInt(j, "from", w.from);
    w.to = jsonInt(j, "to", w.to);
    return w;
}

// 地面と環境光。キーは XML の属性名と同じ（size = 物理の半寸法、visual =
// 見える地面の半寸法）。ブラウザの World 節（Inspector）とやり取りする。
// ---- プレハブの JSON ---------------------------------------------------------
inline nlohmann::json toJson(const PartDesc& p) {
    nlohmann::json j;
    j["name"] = p.name;
    j["type"] = partKindName(p.kind);
    j["mesh"] = p.mesh;
    j["position"] = toJson(p.position);
    j["rotation"] = toJson(p.rotation);
    j["size"] = toJson(p.size);
    j["color"] = colorToHex(p.color);
    j["material"] = toJson(p.material);
    j["socket"] = p.socket;
    j["collide"] = p.collide;
    j["visible"] = p.visible;
    j["anim"] = p.anim;
    return j;
}
inline PartDesc partFromJson(const nlohmann::json& j, const PartDesc& base) {
    PartDesc p = base;
    if (!j.is_object()) return p;
    if (j.contains("name") && j["name"].is_string()) p.name = j["name"];
    if (j.contains("type") && j["type"].is_string()) {
        p.kind = partKindFromName(j["type"], p.kind);
    }
    if (j.contains("mesh") && j["mesh"].is_string()) p.mesh = j["mesh"];
    p.position = vec3FromJson(j.value("position", nlohmann::json()), p.position);
    p.rotation = vec3FromJson(j.value("rotation", nlohmann::json()), p.rotation);
    p.size = vec3FromJson(j.value("size", nlohmann::json()), p.size);
    if (j.contains("color") && j["color"].is_string()) {
        p.color = colorFromHex(j["color"], p.color);
    }
    if (j.contains("material")) {
        p.material = materialFromJson(j["material"], p.material);
    }
    if (j.contains("socket") && j["socket"].is_string()) p.socket = j["socket"];
    if (j.contains("collide") && j["collide"].is_boolean()) p.collide = j["collide"];
    if (j.contains("visible") && j["visible"].is_boolean()) p.visible = j["visible"];
    if (j.contains("anim") && j["anim"].is_string()) p.anim = j["anim"];
    return p;
}
// 有限でない値（NaN と ±∞）は既定値（PartDesc の初期値）。
inline PartDesc clampPart(PartDesc p) {
    const PartDesc d;
    const auto cl = clampOrFallback;
    p.position.x = cl(p.position.x, -100.0, 100.0, d.position.x);
    p.position.y = cl(p.position.y, -100.0, 100.0, d.position.y);
    p.position.z = cl(p.position.z, -100.0, 100.0, d.position.z);
    // 下限 1 mm（ねじ・小さな部品のような mm の大きさの物を書けるように。0 やマイナスだけを止める）。
    p.size.x = cl(p.size.x, 0.001, 50.0, d.size.x);
    p.size.y = cl(p.size.y, 0.001, 50.0, d.size.y);
    p.size.z = cl(p.size.z, 0.001, 50.0, d.size.z);
    if (p.name.size() > 64) p.name.resize(64);
    if (p.socket.size() > 32) p.socket.resize(32);
    if (p.anim.size() > kMaxPartAnimBytes) {
        p.anim.resize(utf8PrefixLength(p.anim, kMaxPartAnimBytes));
    }
    p.material = clampMaterial(p.material);
    // 当たり判定は車体に固定の箱 / 球 / 円柱だけ（車輪に付く部品は動くので
    // 複合形状にできない。メッシュ部品の当たり形状は未対応）。
    if (!p.socket.empty() || p.kind == PartKind::Mesh) p.collide = false;
    return p;
}
inline nlohmann::json toJson(const PrefabDesc& d) {
    nlohmann::json j;
    j["name"] = d.name;
    j["parts"] = nlohmann::json::array();
    for (const auto& p : d.parts) j["parts"].push_back(toJson(p));
    return j;
}

// ---- ノード式（計算式アセット）の JSON --------------------------------------
// 型は formula/Formula.h（Chrono も JSON も知らない側）。ここはブラウザ API
// との変換だけ。ノードの params は数値の配列で、"1 2 3" の文字列でも受ける
// （折れ線の点列を打ちやすいように）。
inline std::vector<double> numberList(const nlohmann::json& j) {
    std::vector<double> out;
    if (j.is_array()) {
        for (const auto& e : j) {
            if (e.is_number()) out.push_back(e.get<double>());
        }
    } else if (j.is_number()) {
        out.push_back(j.get<double>());
    } else if (j.is_string()) {
        const std::string s = j.get<std::string>();
        std::size_t i = 0;
        while (i < s.size()) {
            while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t' ||
                                    s[i] == '\n')) ++i;
            if (i >= s.size()) break;
            char* end = nullptr;
            const double v = std::strtod(s.c_str() + i, &end);
            const std::size_t used = std::size_t(end - (s.c_str() + i));
            if (used == 0) break;
            out.push_back(v);
            i += used;
        }
    }
    if (out.size() > 128) out.resize(128);
    return out;
}
// ポート名（in / out の name）: 英数字と _ に加えて、制御器の信号名
// （"joint:arm.angle" のような - control/ControlSignals.h）に使う : . - も
// 通す。かな・漢字など（isNameCodepoint）も可（var:電池電力、scope:車速）。96 バイトまで。
inline std::string sanitizePortName(const std::string& name) {
    std::string out;
    for (std::size_t i = 0; i < name.size();) {
        const std::size_t b = i;
        const char32_t c = nextCodepoint(name, i);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == ':' || c == '.' ||
                        c == '-' || isNameCodepoint(c);
        if (!ok) continue;
        if (out.size() + (i - b) > 96) break;
        out.append(name, b, i - b);
    }
    return out;
}
// ノードに付ける名前・コメント（1 行の文。改行と制御文字は空白に）。
inline std::string sanitizeNoteText(std::string s, std::size_t maxBytes) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    }
    const std::size_t b = s.find_first_not_of(' ');
    if (b == std::string::npos) return {};
    s = s.substr(b, s.find_last_not_of(' ') - b + 1);
    return s.substr(0, utf8PrefixLength(s, maxBytes));
}
inline nlohmann::json toJson(const wizengine::formula::FormulaNodeDesc& n) {
    nlohmann::json j;
    j["id"] = n.id;
    j["type"] = n.kind;
    j["name"] = n.name;
    j["params"] = n.params;
    j["x"] = n.x;
    j["y"] = n.y;
    if (!n.group.empty()) j["group"] = n.group;  // 関数の呼び出し（FormulaGroupDesc::id）
    if (!n.label.empty()) j["label"] = n.label;
    if (!n.section.empty()) j["section"] = n.section;
    if (n.line > 0) j["line"] = n.line;
    return j;
}
inline wizengine::formula::FormulaNodeDesc formulaNodeFromJson(
    const nlohmann::json& j, const wizengine::formula::FormulaNodeDesc& base) {
    wizengine::formula::FormulaNodeDesc n = base;
    if (!j.is_object()) return n;
    n.id = jsonInt(j, "id", n.id);
    if (j.contains("type") && j["type"].is_string()) n.kind = j["type"];
    if (j.contains("name") && j["name"].is_string()) {
        n.name = sanitizePortName(j["name"].get<std::string>());
    }
    if (j.contains("label") && j["label"].is_string()) n.label = j["label"].get<std::string>();
    if (j.contains("note") && j["note"].is_string()) n.note = j["note"].get<std::string>();
    if (j.contains("params")) n.params = numberList(j["params"]);
    if (j.contains("value") && j["value"].is_number()) {
        n.params = {j["value"].get<double>()};
    }
    n.x = jsonNumber(j, "x", n.x);
    n.y = jsonNumber(j, "y", n.y);
    return n;
}
inline wizengine::formula::FormulaNodeDesc clampFormulaNode(
    wizengine::formula::FormulaNodeDesc n) {
    // 位置の有限でない値（NaN と ±∞）は既定値（FormulaNodeDesc の初期値）。
    const wizengine::formula::FormulaNodeDesc d;
    n.x = clampOrFallback(n.x, 0.0, 20000.0, d.x);
    n.y = clampOrFallback(n.y, 0.0, 20000.0, d.y);
    if (n.params.size() > 128) n.params.resize(128);
    // 有限でない値（NaN と ±∞）は 0（引数の既定値）。
    for (double& v : n.params) v = clampOrFallback(v, -1e12, 1e12, 0.0);
    n.name = sanitizePortName(n.name);
    n.label = sanitizeNoteText(n.label, 96);
    n.note = sanitizeNoteText(n.note, 400);
    return n;
}
inline nlohmann::json toJson(const wizengine::formula::FormulaWireDesc& w) {
    nlohmann::json j;
    j["from"] = w.from;
    j["fromPort"] = w.fromPort;
    j["to"] = w.to;
    j["port"] = w.port;
    return j;
}
inline wizengine::formula::FormulaWireDesc formulaWireFromJson(const nlohmann::json& j) {
    wizengine::formula::FormulaWireDesc w;
    w.from = jsonInt(j, "from", -1);
    w.fromPort = jsonInt(j, "fromPort", 0);
    w.to = jsonInt(j, "to", -1);
    w.port = jsonInt(j, "port", 0);
    return w;
}
inline nlohmann::json toJson(const wizengine::formula::FormulaGraphDesc& g) {
    nlohmann::json j;
    j["name"] = g.name;
    // コメントは表（notes）にまとめ、ノードと呼び出しは番号で指す（同じ関数を何度も呼ぶと
    // 同じコメントが呼び出しの数だけ並ぶため）。
    nlohmann::json notes = nlohmann::json::array();
    std::map<std::string, std::size_t> noteIndex;
    const auto noteId = [&](const std::string& s) {
        const auto it = noteIndex.emplace(s, noteIndex.size());
        if (it.second) notes.push_back(s);
        return it.first->second;
    };
    j["nodes"] = nlohmann::json::array();
    for (const auto& n : g.nodes) {
        nlohmann::json e = toJson(n);
        if (!n.note.empty()) e["note"] = noteId(n.note);
        j["nodes"].push_back(std::move(e));
    }
    j["wires"] = nlohmann::json::array();
    for (const auto& w : g.wires) j["wires"].push_back(toJson(w));
    // 数式の関数（def）の呼び出し（テキストから起こしたときだけ）。ノードエディタは
    // 呼び出しを 1 つの箱にまとめ、開くと中のノードを見せる（web/formulaview.js）。
    if (!g.groups.empty()) {
        nlohmann::json gs = nlohmann::json::array();
        for (const auto& gd : g.groups) {
            nlohmann::json e;
            e["id"] = gd.id;
            e["func"] = gd.func;
            e["parent"] = gd.parent;
            e["line"] = gd.line;
            e["library"] = gd.library;
            if (!gd.module.empty()) e["module"] = gd.module;
            e["params"] = gd.params;
            e["outputs"] = gd.outputs;
            e["paramNodes"] = gd.paramNodes;
            e["outputNodes"] = gd.outputNodes;
            if (!gd.label.empty()) e["label"] = gd.label;
            if (!gd.section.empty()) e["section"] = gd.section;
            if (!gd.note.empty()) e["note"] = noteId(gd.note);
            if (!gd.doc.empty()) e["doc"] = noteId(gd.doc);
            gs.push_back(std::move(e));
        }
        j["groups"] = std::move(gs);
    }
    if (!notes.empty()) j["notes"] = std::move(notes);
    return j;
}

// ---- 制御器（ノード式をブロック線図として回す。control/ControlSignals.h）--
// 計算式アセットを名前で参照し、シミュレート中に物理スレッドで回す。式の
// in / out ノードの name がセンサ / アクチュエータ（"joint:arm.angle" など）。
// 文書ではルートの <control> の <controller formula period enabled/>。
struct ControllerDesc {
    std::string formula;   // 計算式アセットの名前
    double period = 0.0;   // 実行周期 (s)。0 = 物理の毎ステップ。出力は次の実行まで保持
    bool enabled = true;
};
inline ControllerDesc clampController(ControllerDesc c) {
    c.formula = sanitizeEventName(c.formula);
    c.period = clampOrFallback(c.period, 0.0, 10.0, ControllerDesc().period);
    return c;
}
inline nlohmann::json toJson(const ControllerDesc& c) {
    nlohmann::json j;
    j["formula"] = c.formula;
    j["period"] = c.period;
    j["enabled"] = c.enabled;
    return j;
}
// 送られてきたキーだけ上書き（部分更新）。
inline ControllerDesc controllerFromJson(const nlohmann::json& j, ControllerDesc base) {
    if (!j.is_object()) return base;
    if (j.contains("formula") && j["formula"].is_string()) base.formula = j["formula"];
    base.period = jsonNumber(j, "period", base.period);
    if (j.contains("enabled") && j["enabled"].is_boolean()) base.enabled = j["enabled"];
    return clampController(base);
}

// 組ごとの置き直し（文書の <control><jump time ref bodies pos quat/>）。シミュレートの時刻が
// time に達した最初のステップの前に、基準の体 ref が姿勢 (pos, quat)（ワールド）になる剛体変換 D を
// 求め、ref と bodies（空白区切りの名前）の全部に D を掛ける: 姿勢は相対の位置・向きを保ったまま
// 動き、速度・角速度は D の回転で回す（= 体の座標で見た速度を保つ）。1 走行に 1 回だけ。
// 物理の約束の placeBody（速度 0）と setBodyVelocity だけで書くので、どの物理でも同じに効く。
struct JumpDesc {
    double time = 0.0;      // 跳ぶ時刻 (s、シミュレートの時刻)
    std::string ref;        // 基準の体の名前
    std::string bodies;     // 一緒に動かす体の名前（空白区切り。ref は書かなくても入る）
    Vec3d pos{0.0, 0.0, 0.0};
    double quat[4] = {1.0, 0.0, 0.0, 0.0};  // w x y z（読むときに正規化する）
};

// 制御器のパラメータ（文書の <control><param name value min max/>）。式からは
// センサ param:<名前> で読み、ブラウザのスライダーで**シミュレート中に**変えられる
// （次の物理ステップから効く。式を作り直さないので PID の積分などは消えない）。
// アクセル開度・目標値・ゲインのように、走らせながら触りたい値の置き場。
struct ParamDesc {
    std::string name;
    double value = 0.0;
    double min = 0.0;   // スライダーの範囲（value もこの範囲に丸める）
    double max = 1.0;
    // 表示（制御盤・World タブ）。label は空 = name を出す。step は 0 = 自動
    // （範囲の約 1/200）、> 0 ならその刻みに丸める。min 0・max 1・step 1 の
    // パラメータはスイッチ（オン / オフ）として出す。
    std::string label;
    double step = 0.0;
    // 選択肢（"ダイナモ|フリーラン|車両" のように | 区切り）。空でなければ値は
    // 項目の番号（0 始まり）で、min 0・max = 項目数 - 1・step 1 に揃える。
    // 制御盤は切り替えボタン、World タブはプルダウンで出す。
    std::string options;
};
// 選択肢の文字列を項目に分ける（空の項目は落とさない = 番号がずれない）。
inline std::vector<std::string> paramOptionList(const std::string& options) {
    std::vector<std::string> out;
    if (options.empty()) return out;
    std::string cur;
    for (const char c : options) {
        if (c == '|') { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}
// 表示用の自由な文字列（日本語可）: 制御文字を落として長さを抑える（UTF-8 の
// 途中で切らないよう、先頭バイトの位置で切る）。
inline std::string sanitizeLabel(const std::string& in, std::size_t maxBytes = 120) {
    std::string out;
    for (const char c : in) {
        if (static_cast<unsigned char>(c) < 0x20) continue;
        out.push_back(c);
    }
    if (out.size() > maxBytes) {
        std::size_t cut = maxBytes;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out.resize(cut);
    }
    return out;
}
inline ParamDesc clampParam(ParamDesc p) {
    p.name = sanitizeEventName(p.name);
    p.label = sanitizeLabel(p.label, 80);
    p.options = sanitizeLabel(p.options, 400);
    {
        std::vector<std::string> opts = paramOptionList(p.options);
        if (opts.size() > 16) opts.resize(16);
        if (opts.size() < 2) {
            p.options.clear();  // 1 個だけの選択肢は意味が無い
        } else {
            std::string joined;
            for (std::size_t i = 0; i < opts.size(); ++i) joined += (i ? "|" : "") + opts[i];
            p.options = joined;
            p.min = 0.0;
            p.max = double(opts.size() - 1);
            p.step = 1.0;
        }
    }
    // 使える値か。NaN と ±1e300 の外（±∞ を含む）は d。巨大な値を端に寄せずに
    // 既定値へ戻すのは、max - min（step の上限）が ∞ にあふれないため。
    auto finite = [](double v, double d) {
        const bool isNumber = !std::isnan(v);
        const bool withinBounds = v < 1e300 && v > -1e300;
        return (isNumber && withinBounds) ? v : d;
    };
    p.min = finite(p.min, 0.0);
    p.max = finite(p.max, 1.0);
    if (p.max < p.min) std::swap(p.min, p.max);
    if (p.max == p.min) p.max = p.min + 1.0;
    p.step = finite(p.step, 0.0);
    if (p.step < 0.0) p.step = 0.0;
    if (p.step > p.max - p.min) p.step = p.max - p.min;
    p.value = finite(p.value, p.min);
    if (p.value < p.min) p.value = p.min;
    if (p.value > p.max) p.value = p.max;
    // 項目の番号（options があれば min = 0 なので value は 0 以上）。
    if (!p.options.empty()) p.value = double(roundToInt(p.value, 0));
    return p;
}
inline nlohmann::json toJson(const ParamDesc& p) {
    nlohmann::json j;
    j["name"] = p.name;
    j["value"] = p.value;
    j["min"] = p.min;
    j["max"] = p.max;
    j["label"] = p.label;
    j["step"] = p.step;
    j["options"] = p.options;
    return j;
}
// 送られてきたキーだけ上書き（部分更新）。
inline ParamDesc paramFromJson(const nlohmann::json& j, ParamDesc base) {
    if (!j.is_object()) return base;
    if (j.contains("name") && j["name"].is_string()) base.name = j["name"];
    base.value = jsonNumber(j, "value", base.value);
    base.min = jsonNumber(j, "min", base.min);
    base.max = jsonNumber(j, "max", base.max);
    if (j.contains("label") && j["label"].is_string()) base.label = j["label"];
    base.step = jsonNumber(j, "step", base.step);
    if (j.contains("options") && j["options"].is_string()) {
        base.options = j["options"];
        // 選択肢を外したら刻みは自動に戻す（step 1 のままだと別の物に見える）。
        if (base.options.empty() && !j.contains("step")) base.step = 0.0;
    }
    return clampParam(base);
}

// 制御盤のグラフ（文書の <control><chart title signals span/>）。signals は
// "計算式の名前/入出力の名前"（例 "dyno/scope:torque_Nm"）の並びで、制御器の
// 記録（/control）の列を指す。span は表示する時間幅 (s)、0 = 記録の全部。
struct ChartDesc {
    std::string title;
    std::vector<std::string> signals;
    double span = 10.0;
};
inline std::string sanitizeChartSignal(const std::string& s) {
    const std::size_t slash = s.find('/');
    if (slash == std::string::npos) return "";
    const std::string f = sanitizeEventName(s.substr(0, slash));
    const std::string port = sanitizePortName(s.substr(slash + 1));
    if (f.empty() || port.empty()) return "";
    return f + "/" + port;
}
inline ChartDesc clampChart(ChartDesc c) {
    c.title = sanitizeLabel(c.title, 80);
    std::vector<std::string> sig;
    for (const auto& s : c.signals) {
        const std::string t = sanitizeChartSignal(s);
        if (t.empty() || std::find(sig.begin(), sig.end(), t) != sig.end()) continue;
        sig.push_back(t);
        if (sig.size() >= 12) break;
    }
    c.signals = std::move(sig);
    c.span = clampOrFallback(c.span, 0.0, 3600.0, ChartDesc().span);
    return c;
}
inline nlohmann::json toJson(const ChartDesc& c) {
    nlohmann::json j;
    j["title"] = c.title;
    j["signals"] = c.signals;
    j["span"] = c.span;
    return j;
}
// 送られてきたキーだけ上書き（部分更新）。
inline ChartDesc chartFromJson(const nlohmann::json& j, ChartDesc base) {
    if (!j.is_object()) return base;
    if (j.contains("title") && j["title"].is_string()) base.title = j["title"];
    if (j.contains("signals") && j["signals"].is_array()) {
        base.signals.clear();
        for (const auto& v : j["signals"]) {
            if (v.is_string()) base.signals.push_back(v.get<std::string>());
        }
    }
    base.span = jsonNumber(j, "span", base.span);
    return clampChart(base);
}

// 時系列の表（文書の <control><table name file rate time loop outside/>）。CSV の
// 列を、制御器のセンサ table:<名前>.<列名> で読む（地震波形・走行ログ・目標値の
// 軌道など。読み手は control/TableData）。値は再生時刻で線形補間する。
//   file    … assets/ 相対の .csv / .tsv / .txt
//   rate    … サンプリング周波数 (Hz)。0 = 自動（前置きの "SAMPLING RATE= 100Hz" か
//             時刻の列から。どちらも無ければ 100 Hz）
//   time    … 時刻の列の名前。空 = 自動（time / t / sec / s という列があればそれ）
//   loop    … 終わりまで行ったら頭へ戻る
//   outside … 範囲の外の値。"hold" = 端の値、"zero" = 0
//   columns … 見出しの無いファイルの列の名前（空白区切り、左から。"NS EW UD"。1 列多い
//             ファイルの先頭は時刻の列）。見出しのあるファイルでは使わない
inline constexpr std::size_t kMaxTables = 32;
struct TableDesc {
    std::string name;
    std::string file;
    double rate = 0.0;
    std::string time;
    bool loop = false;
    std::string outside = "hold";
    std::string columns;
};
// columns を名前の並びに分ける（空白かカンマ区切り）。
inline std::vector<std::string> tableColumnNames(const std::string& columns) {
    std::vector<std::string> out(1);
    for (const char c : columns) {
        if (c == ' ' || c == ',' || c == '\t') {
            if (!out.back().empty()) out.emplace_back();
        } else {
            out.back().push_back(c);
        }
    }
    if (out.back().empty()) out.pop_back();
    return out;
}
// 表のファイルとして受ける拡張子（小文字にして比べる）。
inline bool tableFileExtension(const std::string& file) {
    const std::size_t dot = file.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = file.substr(dot);
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return ext == ".csv" || ext == ".tsv" || ext == ".txt";
}
inline bool tableFileAllowed(const std::string& file) {
    return assetFileAllowed(file) && tableFileExtension(file);
}
inline TableDesc clampTable(TableDesc t) {
    t.name = sanitizeEventName(t.name);
    if (t.file.size() > 260 || !tableFileAllowed(t.file)) t.file.clear();
    t.rate = clampOrFallback(t.rate, 0.0, 1.0e6, 0.0);
    t.time = sanitizeLabel(t.time, 64);
    if (t.outside != "zero") t.outside = "hold";
    t.columns = sanitizeLabel(t.columns, 400);
    return t;
}
inline nlohmann::json toJson(const TableDesc& t) {
    nlohmann::json j;
    j["name"] = t.name;
    j["file"] = t.file;
    j["rate"] = t.rate;
    j["time"] = t.time;
    j["loop"] = t.loop;
    j["outside"] = t.outside;
    j["columns"] = t.columns;
    return j;
}

inline nlohmann::json toJson(const GroundDesc& g) {
    nlohmann::json j;
    j["enabled"] = g.enabled;
    j["pos"] = toJson(g.position);
    j["rot"] = toJson(g.rotation);
    j["size"] = g.half;
    j["visual"] = g.visualHalf;
    j["texture"] = g.texture;
    j["tile"] = g.tile;
    j["color"] = colorToHex(g.tint);
    j["roughness"] = g.roughness;
    j["metallic"] = g.metallic;
    return j;
}

inline GroundDesc groundFromJson(const nlohmann::json& j,
                                 const GroundDesc& base) {
    GroundDesc g = base;
    if (!j.is_object()) return g;
    if (j.contains("enabled") && j["enabled"].is_boolean()) {
        g.enabled = j["enabled"].get<bool>();
    }
    if (const auto pit = j.find("pos"); pit != j.end()) {
        g.position = vec3FromJson(*pit, g.position);  // オブジェクト以外は無視
    }
    if (const auto rit = j.find("rot"); rit != j.end()) {
        g.rotation = vec3FromJson(*rit, g.rotation);
    }
    g.half = jsonNumber(j, "size", g.half);
    g.visualHalf = jsonNumber(j, "visual", g.visualHalf);
    if (j.contains("texture") && j["texture"].is_string()) {
        // 空 = 市松模様。パスとして不正なもの（".." 等）は無視して現状維持。
        const std::string t = j["texture"];
        if (t.empty() || assetFileAllowed(t)) g.texture = t;
    }
    g.tile = jsonNumber(j, "tile", g.tile);
    if (j.contains("color") && j["color"].is_string()) {
        g.tint = colorFromHex(j["color"], g.tint);
    }
    g.roughness = jsonNumber(j, "roughness", g.roughness);
    g.metallic = jsonNumber(j, "metallic", g.metallic);
    return g;
}

inline nlohmann::json toJson(const EnvironmentDesc& e) {
    nlohmann::json j;
    j["hdr"] = e.hdr;
    j["intensity"] = e.intensity;
    j["skybox"] = e.skybox;
    j["sky"] = e.sky;
    j["skyIntensity"] = e.skyIntensity;
    return j;
}

inline EnvironmentDesc environmentFromJson(const nlohmann::json& j,
                                           const EnvironmentDesc& base) {
    EnvironmentDesc e = base;
    if (!j.is_object()) return e;
    if (j.contains("hdr") && j["hdr"].is_string()) {
        // 空 = 環境マップ無し。不正なパスは無視して現状維持。
        const std::string h = j["hdr"];
        if (h.empty() || assetFileAllowed(h)) e.hdr = h;
    }
    e.intensity = jsonNumber(j, "intensity", e.intensity);
    if (j.contains("skybox") && j["skybox"].is_boolean()) {
        e.skybox = j["skybox"].get<bool>();
    }
    if (j.contains("sky") && j["sky"].is_string()) {
        const std::string s = j["sky"];
        if (s.empty() || assetFileAllowed(s)) e.sky = s;
    }
    e.skyIntensity = jsonNumber(j, "skyIntensity", e.skyIntensity);
    return e;
}

// テレイン。キーは XML の属性名と同じ（pos = {x,y,z} で y は最低点）に、
// 実行時だけの size（全幅）/ resolution / height を足したもの。色だけは
// 地面と同じく "color"（"#rrggbb"）。
inline nlohmann::json toJson(const TerrainDesc& t) {
    nlohmann::json j;
    j["data"] = t.data;
    j["guid"] = t.guid;
    j["size"] = t.size;
    j["resolution"] = t.resolution;
    j["height"] = t.height;
    j["pos"] = toJson(t.position);
    j["rot"] = toJson(t.rotation);
    j["color"] = colorToHex(t.color);
    j["roughness"] = t.roughness;
    j["metallic"] = t.metallic;
    return j;
}

// 実数を整数の範囲へ丸めて詰める。有限でない値（NaN と ±∞）は fallback、有限で
// 範囲の外は端（int へのそのままの変換は範囲外・NaN で未定義動作になるので、
// 範囲を決めてから変換する）。
inline long long roundedInteger(double v, long long lo, long long hi,
                                long long fallback) {
    if (!std::isfinite(v)) return fallback;
    if (v <= double(lo)) return lo;
    if (v >= double(hi)) return hi;
    return static_cast<long long>(std::llround(v));
}

// 部分更新: 送られたキーだけ base から変える（edit.ground と同じ流儀）。
// 型違いのキーは無視。範囲の丸めは呼び出し側が clampTerrain で掛ける。
// data / guid は受けない（名前の変更・開くは別の口 = ここで書き換えると
// 別のファイルを指してしまう）。
inline TerrainDesc terrainFromJson(const nlohmann::json& j,
                                   const TerrainDesc& base) {
    TerrainDesc t = base;
    if (!j.is_object()) return t;
    t.size = jsonNumber(j, "size", t.size);
    // 整数のキーは実数で受けてから丸める（jsonInt は範囲外の値で int への
    // 変換が未定義になりうるため、ここで範囲を決めてから詰める）。
    t.resolution = int(roundedInteger(jsonNumber(j, "resolution", t.resolution),
                                      1, kTerrainMaxResolution, t.resolution));
    t.height = jsonNumber(j, "height", t.height);
    if (const auto pit = j.find("pos"); pit != j.end()) {
        t.position = vec3FromJson(*pit, t.position);  // オブジェクト以外は無視
    }
    if (const auto rit = j.find("rot"); rit != j.end()) {
        t.rotation = vec3FromJson(*rit, t.rotation);
    }
    if (j.contains("color") && j["color"].is_string()) {
        t.color = colorFromHex(j["color"], t.color);
    }
    t.roughness = jsonNumber(j, "roughness", t.roughness);
    t.metallic = jsonNumber(j, "metallic", t.metallic);
    return t;
}

// 描画品質。キーは XML の属性名と同じで、Inspector の「描画」節が使う。
inline nlohmann::json toJson(const RenderDesc& r) {
    nlohmann::json j;
    j["shadowMap"] = r.shadowMap;
    j["cascades"] = r.cascades;
    j["shadow"] = r.shadow;
    j["contactShadows"] = r.contactShadows;
    j["msaa"] = r.msaa;
    j["taa"] = r.taa;
    j["fxaa"] = r.fxaa;
    j["postprocess"] = r.postProcess;
    j["ssao"] = r.ssao;
    j["ssaoIntensity"] = r.ssaoIntensity;
    j["bloom"] = r.bloom;
    j["ssr"] = r.ssr;
    j["dof"] = r.dof;
    j["dofBlur"] = r.dofBlur;
    j["vignette"] = r.vignette;
    j["aperture"] = r.aperture;
    j["shutter"] = r.shutter;
    j["sensitivity"] = r.sensitivity;
    j["tonemap"] = r.tonemap;
    j["contrast"] = r.contrast;
    j["saturation"] = r.saturation;
    j["temperature"] = r.temperature;
    j["tint"] = r.tint;
    return j;
}

// 送られてきたキーだけ上書き（部分更新）。"preset" があれば**先に**その
// 組み合わせへ切り替えてから、残りのキーで上書きする（ボタンを押しながら
// 1 つだけ変える、が自然に書けるように）。
inline RenderDesc renderFromJson(const nlohmann::json& j,
                                 const RenderDesc& base) {
    RenderDesc r = base;
    if (!j.is_object()) return r;
    if (j.contains("preset") && j["preset"].is_string()) {
        r = renderPreset(j["preset"].get<std::string>());
    }
    r.shadowMap = jsonInt(j, "shadowMap", r.shadowMap);
    r.cascades = jsonInt(j, "cascades", r.cascades);
    if (j.contains("shadow") && j["shadow"].is_string()) {
        r.shadow = j["shadow"].get<std::string>();
    }
    if (j.contains("contactShadows") && j["contactShadows"].is_boolean()) {
        r.contactShadows = j["contactShadows"].get<bool>();
    }
    r.msaa = jsonInt(j, "msaa", r.msaa);
    if (j.contains("taa") && j["taa"].is_boolean()) r.taa = j["taa"].get<bool>();
    if (j.contains("fxaa") && j["fxaa"].is_boolean()) {
        r.fxaa = j["fxaa"].get<bool>();
    }
    if (j.contains("postprocess") && j["postprocess"].is_boolean()) {
        r.postProcess = j["postprocess"].get<bool>();
    }
    if (j.contains("ssao") && j["ssao"].is_boolean()) {
        r.ssao = j["ssao"].get<bool>();
    }
    r.ssaoIntensity = jsonNumber(j, "ssaoIntensity", r.ssaoIntensity);
    r.bloom = jsonNumber(j, "bloom", r.bloom);
    if (j.contains("ssr") && j["ssr"].is_boolean()) r.ssr = j["ssr"].get<bool>();
    r.dof = jsonNumber(j, "dof", r.dof);
    r.dofBlur = jsonNumber(j, "dofBlur", r.dofBlur);
    r.vignette = jsonNumber(j, "vignette", r.vignette);
    r.aperture = jsonNumber(j, "aperture", r.aperture);
    r.shutter = jsonNumber(j, "shutter", r.shutter);
    r.sensitivity = jsonNumber(j, "sensitivity", r.sensitivity);
    if (j.contains("tonemap") && j["tonemap"].is_string()) {
        r.tonemap = j["tonemap"].get<std::string>();
    }
    r.contrast = jsonNumber(j, "contrast", r.contrast);
    r.saturation = jsonNumber(j, "saturation", r.saturation);
    r.temperature = jsonNumber(j, "temperature", r.temperature);
    r.tint = jsonNumber(j, "tint", r.tint);
    return clampRender(r);
}

inline nlohmann::json toJson(const SimSettings& s) {
    nlohmann::json j;
    j["gravity"] = s.gravity;
    j["gravityX"] = s.gravityX;
    j["gravityZ"] = s.gravityZ;
    j["gravityField"] = s.gravityField;
    j["gravityCenter"] =
        nlohmann::json{{"x", s.gravityCenterX}, {"y", s.gravityCenterY}, {"z", s.gravityCenterZ}};
    j["gravityStrength"] = s.gravityStrength;
    j["hz"] = s.hz;
    j["substeps"] = s.substeps;
    j["iterations"] = s.iterations;
    j["envelope"] = s.envelope;
    j["recovery"] = s.recovery;
    j["friction"] = s.friction;
    j["restitution"] = s.restitution;
    j["linearDamping"] = s.linearDamping;
    j["angularDamping"] = s.angularDamping;
    j["airDensity"] = s.airDensity;
    j["wind"] = nlohmann::json{{"x", s.windX}, {"y", s.windY}, {"z", s.windZ}};
    j["airDrag"] = s.airDrag;
    j["airLift"] = s.airLift;
    j["airMagnus"] = s.airMagnus;
    j["airAtmosphere"] = s.airAtmosphere;
    j["airTemperature"] = s.airTemperature;
    j["airHumidity"] = s.airHumidity;
    j["airPressure"] = s.airPressure;
    j["airAltitude"] = s.airAltitude;
    j["sleeping"] = s.sleeping;
    j["integrator"] = s.integrator;
    j["solver"] = s.solver;
    j["combine"] = s.combine;
    j["contact"] = s.contact;
    j["young"] = s.young;
    j["poisson"] = s.poisson;
    j["modal"] = s.modal;
    return j;
}

inline SimSettings simFromJson(const nlohmann::json& j, const SimSettings& base) {
    SimSettings s = base;
    if (!j.is_object()) return s;
    s.gravity = jsonNumber(j, "gravity", s.gravity);
    s.gravityX = jsonNumber(j, "gravityX", s.gravityX);
    s.gravityZ = jsonNumber(j, "gravityZ", s.gravityZ);
    if (j.contains("gravityField") && j["gravityField"].is_string()) {
        s.gravityField = j["gravityField"].get<std::string>();
    }
    if (j.contains("gravityCenter") && j["gravityCenter"].is_object()) {
        const auto& c = j["gravityCenter"];
        s.gravityCenterX = jsonNumber(c, "x", s.gravityCenterX);
        s.gravityCenterY = jsonNumber(c, "y", s.gravityCenterY);
        s.gravityCenterZ = jsonNumber(c, "z", s.gravityCenterZ);
    }
    s.gravityStrength = jsonNumber(j, "gravityStrength", s.gravityStrength);
    s.hz = j.value("hz", s.hz);
    s.substeps = j.value("substeps", s.substeps);
    s.iterations = j.value("iterations", s.iterations);
    s.envelope = j.value("envelope", s.envelope);
    s.recovery = j.value("recovery", s.recovery);
    s.friction = j.value("friction", s.friction);
    s.restitution = j.value("restitution", s.restitution);
    s.linearDamping = j.value("linearDamping", s.linearDamping);
    s.angularDamping = j.value("angularDamping", s.angularDamping);
    s.airDensity = jsonNumber(j, "airDensity", s.airDensity);
    if (const auto it = j.find("wind"); it != j.end() && it->is_object()) {
        s.windX = jsonNumber(*it, "x", s.windX);
        s.windY = jsonNumber(*it, "y", s.windY);
        s.windZ = jsonNumber(*it, "z", s.windZ);
    }
    s.airDrag = jsonNumber(j, "airDrag", s.airDrag);
    s.airLift = jsonNumber(j, "airLift", s.airLift);
    s.airMagnus = jsonNumber(j, "airMagnus", s.airMagnus);
    if (const auto it = j.find("airAtmosphere"); it != j.end() && it->is_boolean()) {
        s.airAtmosphere = it->get<bool>();
    }
    s.airTemperature = jsonNumber(j, "airTemperature", s.airTemperature);
    s.airHumidity = jsonNumber(j, "airHumidity", s.airHumidity);
    s.airPressure = jsonNumber(j, "airPressure", s.airPressure);
    s.airAltitude = jsonNumber(j, "airAltitude", s.airAltitude);
    s.sleeping = j.value("sleeping", s.sleeping);
    if (j.contains("integrator") && j["integrator"].is_string()) s.integrator = j["integrator"];
    if (j.contains("solver") && j["solver"].is_string()) s.solver = j["solver"];
    if (j.contains("combine") && j["combine"].is_string()) s.combine = j["combine"];
    if (j.contains("contact") && j["contact"].is_string()) s.contact = j["contact"];
    s.young = jsonNumber(j, "young", s.young);
    s.poisson = jsonNumber(j, "poisson", s.poisson);
    s.modal = jsonInt(j, "modal", s.modal);
    return s;
}

inline nlohmann::json toJson(const GizmoSettings& g) {
    nlohmann::json j;
    j["mode"] = gizmoModeName(g.mode);
    j["space"] = gizmoSpaceName(g.space);
    j["snap"] = g.snap;
    j["snapGrid"] = g.snapGrid;
    j["moveStep"] = g.moveStep;
    j["rotateStep"] = g.rotateStep;
    j["scaleStep"] = g.scaleStep;
    j["grid"] = g.marks.grid;
    j["gridStep"] = g.marks.gridStep;
    j["icons"] = g.marks.icons;
    j["jointLines"] = g.marks.jointLines;
    j["centers"] = g.marks.centers;
    j["contacts"] = g.marks.contacts;
    j["colliders"] = g.marks.colliders;
    return j;
}

// グリッドの間隔。下限は使い勝手（100m 幅で 0.25m だと 800 本 =
// これ以上細かくしてもモアレで見えない）。
inline ViewMarks clampMarks(ViewMarks m) {
    if (!std::isfinite(m.gridStep)) m.gridStep = ViewMarks{}.gridStep;
    if (m.gridStep < 0.25) m.gridStep = 0.25;
    if (m.gridStep > 10.0) m.gridStep = 10.0;
    return m;
}

inline GizmoSettings gizmoFromJson(const nlohmann::json& j,
                                   const GizmoSettings& base) {
    GizmoSettings g = base;
    if (!j.is_object()) return g;
    if (j.contains("mode") && j["mode"].is_string()) {
        g.mode = gizmoModeFromName(j["mode"], g.mode);
    }
    if (j.contains("space") && j["space"].is_string()) {
        g.space = gizmoSpaceFromName(j["space"], g.space);
    }
    g.snap = j.value("snap", g.snap);
    g.snapGrid = jsonBool(j, "snapGrid", g.snapGrid);
    g.moveStep = j.value("moveStep", g.moveStep);
    g.rotateStep = j.value("rotateStep", g.rotateStep);
    g.scaleStep = j.value("scaleStep", g.scaleStep);
    g.marks.grid = jsonBool(j, "grid", g.marks.grid);
    g.marks.gridStep = jsonNumber(j, "gridStep", g.marks.gridStep);
    g.marks.icons = jsonBool(j, "icons", g.marks.icons);
    g.marks.jointLines = jsonBool(j, "jointLines", g.marks.jointLines);
    g.marks.centers = jsonBool(j, "centers", g.marks.centers);
    g.marks.contacts = jsonBool(j, "contacts", g.marks.contacts);
    g.marks.colliders = jsonBool(j, "colliders", g.marks.colliders);
    g.marks = clampMarks(g.marks);
    // 刻みが 0 だとスナップの割り算が壊れる。
    if (g.moveStep < 1e-4) g.moveStep = 0.25;
    if (g.rotateStep < 1e-4) g.rotateStep = 15.0;
    if (g.scaleStep < 1e-4) g.scaleStep = 0.1;
    return g;
}

// UI から来た値の常識的な範囲。手書きリクエスト対策のクランプであって、
// チューニングの推奨値ではない。
// 実数の有限でない値（NaN と ±∞）は既定値（SimSettings の初期値）。
inline SimSettings clampSim(SimSettings s) {
    const SimSettings d;
    const auto cl = clampOrFallback;
    const auto clf = clampFloatOrFallback;
    s.gravity = cl(s.gravity, -100.0, 100.0, d.gravity);
    s.gravityX = cl(s.gravityX, -100.0, 100.0, d.gravityX);
    s.gravityZ = cl(s.gravityZ, -100.0, 100.0, d.gravityZ);
    if (s.gravityField != "point" && s.gravityField != "linear") s.gravityField = "uniform";
    s.gravityCenterX = cl(s.gravityCenterX, -1e5, 1e5, d.gravityCenterX);
    s.gravityCenterY = cl(s.gravityCenterY, -1e5, 1e5, d.gravityCenterY);
    s.gravityCenterZ = cl(s.gravityCenterZ, -1e5, 1e5, d.gravityCenterZ);
    s.gravityStrength = cl(s.gravityStrength, -1000.0, 1000.0, d.gravityStrength);
    s.hz = std::clamp(s.hz, 10, 240);
    // 上限 32: エンジンのように 1 周期が数 ms の機構は 240 Hz × 16〜32 で回す
    // （v6_engine.xml）。重さは substeps × iterations にほぼ比例する。
    s.substeps = std::clamp(s.substeps, 1, 32);
    s.iterations = std::clamp(s.iterations, 1, 2000);
    s.envelope = cl(s.envelope, 1e-4, 0.2, d.envelope);
    s.recovery = cl(s.recovery, 0.0, 10.0, d.recovery);
    s.friction = clf(s.friction, 0.0f, 2.0f, d.friction);
    s.restitution = clf(s.restitution, 0.0f, 1.0f, d.restitution);
    s.linearDamping = cl(s.linearDamping, 0.0, 10.0, d.linearDamping);
    s.angularDamping = cl(s.angularDamping, 0.0, 10.0, d.angularDamping);
    s.airDensity = cl(s.airDensity, 0.0, 100.0, d.airDensity);
    s.windX = cl(s.windX, -100.0, 100.0, d.windX);
    s.windY = cl(s.windY, -100.0, 100.0, d.windY);
    s.windZ = cl(s.windZ, -100.0, 100.0, d.windZ);
    s.airDrag = cl(s.airDrag, 0.0, 10.0, d.airDrag);
    s.airLift = cl(s.airLift, 0.0, 10.0, d.airLift);
    s.airMagnus = cl(s.airMagnus, 0.0, 10.0, d.airMagnus);
    // 範囲は fluid/Atmosphere.h の clampAir* と同じ（スクリプトの値もそこで丸める）。
    s.airTemperature = cl(s.airTemperature, -80.0, 80.0, d.airTemperature);
    s.airHumidity = cl(s.airHumidity, 0.0, 100.0, d.airHumidity);
    s.airPressure = cl(s.airPressure, 1000.0, 200000.0, d.airPressure);
    s.airAltitude = cl(s.airAltitude, -500.0, 11000.0, d.airAltitude);
    // 名前の打ち間違いは既定へ（読み込み側が警告を出す。ここは最後の関所）。
    if (!integratorNameValid(s.integrator)) s.integrator = "euler";
    s.solver = currentSolverName(s.solver);
    if (!solverNameValid(s.solver)) s.solver = "bb";
    if (!combineNameValid(s.combine)) s.combine = "min";
    if (!contactNameValid(s.contact)) s.contact = "nsc";
    s.young = cl(s.young, 1000.0, 1.0e12, d.young);
    s.poisson = cl(s.poisson, 0.0, 0.49, d.poisson);
    s.modal = std::clamp(s.modal, 0, 64);
    return s;
}

// 置ける大きさ・質量の範囲。0 やマイナスは Chrono を壊すのでここで止める。
// 有限でない値（NaN と ±∞）は既定値（BodyDesc の初期値）。
inline BodyDesc clampBody(BodyDesc b) {
    const BodyDesc d;
    const auto cl = clampOrFallback;
    // 下限 10 µm（以前は 1 mm で、半径 0.15 mm の粒が黙って直径 1 mm に膨らんだ。その前は 1 cm で、
    // mm の物どうしが重なって弾けた）。
    b.size.x = cl(b.size.x, 1e-5, 50.0, d.size.x);
    b.size.y = cl(b.size.y, 1e-5, 50.0, d.size.y);
    b.size.z = cl(b.size.z, 1e-5, 50.0, d.size.z);
    // 上限 1e9 kg（以前は 1e5 kg = 100 t で、800 t の重りなどが黙って 100 t に丸められ、
    // 書いた慣性モーメントはそのまま = 質量と慣性が食い違った）。
    // 下限 1e-12 kg（以前は 1 g で、0.03 mg の粒が 1 g になった）。
    b.mass = cl(b.mass, 1e-12, 1e9, d.mass);
    b.position.x = cl(b.position.x, -500.0, 500.0, d.position.x);
    b.position.y = cl(b.position.y, -500.0, 500.0, d.position.y);
    b.position.z = cl(b.position.z, -500.0, 500.0, d.position.z);
    b.soft = clampSoft(b.soft);
    // キネマティックは固定より勝つ（両方書かれたら固定を外す）。ソフトボディ・ノード＆ビームは
    // 粒子 / 代理を別の仕組みが動かすので持たない。
    if (b.kinematic) b.fixed = false;
    if (b.hasSoft || !b.nodebeam.empty()) b.kinematic = false;
    b.material = clampMaterial(b.material);
    b.surface = clampSurface(b.surface);
    b.layer = int(cl(double(b.layer), 0.0, double(kCollisionLayers - 1), double(d.layer)));
    {
        // レイヤ一覧: 範囲内の値だけ、重複なし、昇順。
        std::vector<int> nc;
        for (int v : b.nocollide) {
            if (v < 0 || v >= kCollisionLayers) continue;
            if (std::find(nc.begin(), nc.end(), v) == nc.end()) nc.push_back(v);
        }
        std::sort(nc.begin(), nc.end());
        b.nocollide = nc;
    }
    b.velocity.x = cl(b.velocity.x, -1000.0, 1000.0, d.velocity.x);
    b.velocity.y = cl(b.velocity.y, -1000.0, 1000.0, d.velocity.y);
    b.velocity.z = cl(b.velocity.z, -1000.0, 1000.0, d.velocity.z);
    b.angularVelocity.x = cl(b.angularVelocity.x, -36000.0, 36000.0, d.angularVelocity.x);
    b.angularVelocity.y = cl(b.angularVelocity.y, -36000.0, 36000.0, d.angularVelocity.y);
    b.angularVelocity.z = cl(b.angularVelocity.z, -36000.0, 36000.0, d.angularVelocity.z);
    b.force.x = cl(b.force.x, -1.0e7, 1.0e7, d.force.x);
    b.force.y = cl(b.force.y, -1.0e7, 1.0e7, d.force.y);
    b.force.z = cl(b.force.z, -1.0e7, 1.0e7, d.force.z);
    b.torque.x = cl(b.torque.x, -1.0e7, 1.0e7, d.torque.x);
    b.torque.y = cl(b.torque.y, -1.0e7, 1.0e7, d.torque.y);
    b.torque.z = cl(b.torque.z, -1.0e7, 1.0e7, d.torque.z);
    // 慣性: 0 以下は「自動」の 0 にそろえる。com は寸法の上限（50 m）の 2 倍まで。
    for (double* v : {&b.inertia.x, &b.inertia.y, &b.inertia.z}) {
        *v = (std::isfinite(*v) && *v > 0.0) ? std::min(*v, 1.0e9) : 0.0;
    }
    b.com.x = cl(b.com.x, -100.0, 100.0, d.com.x);
    b.com.y = cl(b.com.y, -100.0, 100.0, d.com.y);
    b.com.z = cl(b.com.z, -100.0, 100.0, d.com.z);
    // Trimesh は当たり判定だけの値。見た目に書かれたらメッシュ（名前が
    // あれば）か箱へ。当たり判定の trimesh はメッシュ形状にしか付かない。
    if (b.shape == ShapeKind::Trimesh) {
        b.shape = b.mesh.empty() ? ShapeKind::Box : ShapeKind::Model;
        if (b.shape == ShapeKind::Box && b.collision == ShapeKind::Trimesh) {
            b.collision = ShapeKind::Box;
        }
    }
    if (b.collision == ShapeKind::Trimesh && b.shape != ShapeKind::Model) {
        b.collision = b.shape;
    }
    // ソフトボディの格子は箱か球。凸包 / 三角メッシュの当たり判定は付かない。
    if (b.hasSoft && (b.collision == ShapeKind::Trimesh || b.collision == ShapeKind::Model)) {
        b.collision = ShapeKind::Box;
    }
    // 凸包の部品はモデルの凸包の当たり判定にだけ付く。
    if (b.collision != ShapeKind::Model || b.shape != ShapeKind::Model) b.hullParts = false;
    // geom の無いボディ: 当たり判定も無し（部品だけ）。ソフトボディにはできない
    // （格子は箱か球）ので箱へ倒す。
    if (b.hasSoft && b.shape == ShapeKind::None) {
        b.shape = ShapeKind::Box;
        b.collision = ShapeKind::Box;
    }
    // ノード＆ビーム構造: 代理は geom の無い固定のフレーム（網そのものは NodeBeamComponent の
    // ソルバが動かす。代理が落ちたり当たったりしない）。剛体の車両・粒子のソフトボディとは
    // 併用しない（同じ物を 2 つの仕組みが動かすことになる）。
    b.nodebeam = sanitizeEventName(b.nodebeam);
    if (!b.nodebeam.empty()) {
        b.shape = ShapeKind::None;
        b.collision = ShapeKind::None;
        b.fixed = true;
        b.vehicle = wizengine::vehicle::VehicleDesc{};
        b.hasSoft = false;
        b.mesh.clear();
    }
    // 車輪の剛体のソフトタイヤ: 形の範囲・車軸の向き・変数の名前。
    if (b.hasSoftTire) {
        wizengine::vehicle::TireDesc& t = b.softTire.tire;
        t.soft = true;
        t.radius = std::isfinite(t.radius) ? std::max(0.05, std::min(t.radius, 3.0)) : 0.33;
        t.width = std::isfinite(t.width) ? std::max(0.02, std::min(t.width, 2.0)) : 0.225;
        if (!(t.rimRadius > 0.0)) t.rimRadius = 0.65 * t.radius;   // 形は必ずタイヤらしい形
        wizengine::vehicle::clampSoftTire(t);
        Vec3d& a = b.softTire.axis;
        const double len = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
        if (!std::isfinite(len) || len < 1e-9) a = Vec3d{1.0, 0.0, 0.0};
        else a = Vec3d{a.x / len, a.y / len, a.z / len};
        Vec3d& p = b.softTire.position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) p = Vec3d{};
        b.softTire.force = sanitizePortName(b.softTire.force);
        auto clk = [](double& v, double def) {
            v = std::isfinite(v) ? std::max(1.0e4, std::min(v, 1.0e7)) : def;
        };
        clk(b.softTire.lateral, 160000.0);
        clk(b.softTire.longitudinal, 320000.0);
    }
    if (b.shape == ShapeKind::None) b.collision = ShapeKind::None;
    // 当たり判定なし（collision="none"）は**メッシュの見た目にだけ**許す = 見た目だけの物
    // （スキャンした部屋のガウシアンスプラッティング・飾りのモデル）。物理では形の無い
    // フレームになる。箱 / 球は形そのものが当たりなので見た目に合わせる。ソフトボディも不可。
    const bool visualOnly = b.shape == ShapeKind::Model && !b.hasSoft;
    if (b.collision == ShapeKind::None && b.shape != ShapeKind::None && !visualOnly) {
        b.collision = b.shape;
    }
    // 車輪の部品の有無（hasVehicle = 車輪が 1 本以上）。
    b.hasVehicle = !b.vehicle.wheels.empty();
    return b;
}

// ライトの常識的な範囲。0 やマイナスの強さ・範囲は Filament 側で意味を持たない。
// 有限でない値（NaN と ±∞）は既定値（LightDesc の初期値）。外側の円錐角の既定値は
// 内側の角度より狭くしない（範囲と同じく内側で止める）。
inline LightDesc clampLight(LightDesc l) {
    const LightDesc d;
    const auto cl = clampOrFallback;
    l.position.x = cl(l.position.x, -500.0, 500.0, d.position.x);
    l.position.y = cl(l.position.y, -500.0, 500.0, d.position.y);
    l.position.z = cl(l.position.z, -500.0, 500.0, d.position.z);
    l.intensity = cl(l.intensity, 0.0, 10000000.0, d.intensity);
    l.falloff = cl(l.falloff, 0.1, 500.0, d.falloff);
    l.spotInnerDeg = cl(l.spotInnerDeg, 1.0, 88.0, d.spotInnerDeg);
    const double outerFallback = cl(d.spotOuterDeg, l.spotInnerDeg, 89.0, d.spotOuterDeg);
    l.spotOuterDeg = cl(l.spotOuterDeg, l.spotInnerDeg, 89.0, outerFallback);
    return l;
}

// 置き場所の位置の上限は core/SceneLimits.h の kPlacementMaxMeters、角度 1 つの
// 丸めは core/Clamp.h の clampAngleDegrees。
inline Vec3d clampAngles(Vec3d r) {
    return {clampAngleDegrees(r.x), clampAngleDegrees(r.y), clampAngleDegrees(r.z)};
}

// 地面・環境光の常識的な範囲。0 や負の広さは描画も物理も壊す。
inline GroundDesc clampGround(GroundDesc g) {
    // 有限でない値（NaN と ±∞）は既定値（GroundDesc の初期値。位置は原点）。
    const GroundDesc d;
    const auto cl = clampOrFallback;
    // 位置は各軸 ±kPlacementMaxMeters（テレインと同じ）。
    auto clp = [](double v, double fallback) {
        return clampOrFallback(v, -kPlacementMaxMeters, kPlacementMaxMeters, fallback);
    };
    g.position = {clp(g.position.x, d.position.x), clp(g.position.y, d.position.y),
                  clp(g.position.z, d.position.z)};
    g.rotation = clampAngles(g.rotation);
    g.half = cl(g.half, 1.0, 1000.0, d.half);
    g.visualHalf = cl(g.visualHalf, 1.0, 1000.0, d.visualHalf);
    g.tile = cl(g.tile, kSurfaceTileMin, kSurfaceTileMax, d.tile);
    g.roughness = cl(g.roughness, kRoughnessMin, 1.0, d.roughness);
    g.metallic = cl(g.metallic, 0.0, 1.0, d.metallic);
    return g;
}
// 有限でない値（NaN と ±∞）は既定値（EnvironmentDesc の初期値）。
inline EnvironmentDesc clampEnvironment(EnvironmentDesc e) {
    e.intensity = clampOrFallback(e.intensity, 0.0, 10000000.0, EnvironmentDesc().intensity);
    e.skyIntensity = clampOrFallback(e.skyIntensity, 0.0, 10000000.0, 0.0);
    return e;
}

// テレインの丸めの部品は core/Clamp.h の clampOrFallback（有限でない値（NaN と ±∞）は既定値へ戻す）。

// ノイズ生成の値の範囲: octaves は 0〜16（HeightField の安全弁と同じ）、
// gain は 0〜1、lacunarity は 1〜4、scale は 0.1〜10000 m。
inline TerrainNoiseParams clampTerrainNoise(TerrainNoiseParams n) {
    const TerrainNoiseParams d;
    n.octaves = n.octaves < 0 ? 0
              : (n.octaves > kTerrainMaxOctaves ? kTerrainMaxOctaves : n.octaves);
    n.gain = clampOrFallback(n.gain, 0.0, 1.0, d.gain);
    n.lacunarity = clampOrFallback(n.lacunarity, 1.0, 4.0, d.lacunarity);
    n.scale = clampOrFallback(n.scale, 0.1, 10000.0, d.scale);
    return n;
}

// ノイズの値の読み取り（XML の旧形式の互換読込と JSON の「ノイズで生成」の
// 共通部分）。get(キー, 既定値) が数値を返す口（読めなければ既定値）で、
// 書いていないキーは base のまま。整数のキーは実数で読んでから範囲を決めて
// 詰める（"1e20" を int へそのまま変換しない）。最後に clampTerrainNoise。
template <class GetNumber>
TerrainNoiseParams terrainNoiseFrom(GetNumber get, TerrainNoiseParams n) {
    n.seed = std::uint32_t(roundedInteger(get("seed", double(n.seed)), 0,
                                          4294967295LL, n.seed));
    n.octaves = int(roundedInteger(get("octaves", double(n.octaves)), 0,
                                   kTerrainMaxOctaves, n.octaves));
    n.gain = get("gain", n.gain);
    n.lacunarity = get("lacunarity", n.lacunarity);
    n.scale = get("scale", n.scale);
    return clampTerrainNoise(n);
}

// edit.terrain の generate（オブジェクト）。送られたキーだけ base から変える。
// 型違いのキー・オブジェクトでない JSON は base のまま（投げない）。
inline TerrainNoiseParams terrainNoiseFromJson(const nlohmann::json& j,
                                               const TerrainNoiseParams& base) {
    return terrainNoiseFrom(
        [&j](const char* key, double fallback) { return jsonNumber(j, key, fallback); },
        base);
}

// テレインの常識的な範囲。有限でない値（NaN と ±∞）は既定値へ戻す。
//   * data（テレイン名）は isSafeName（core/SafeName.h、TerrainLibrary と同じ
//     規則 = assets/terrains の直下の名前だけ）を通らなければ空 = 名前無し。
//     guid は normalizedGuidHex（core/Guid.h。不正か全部 0 なら空）。
//   * resolution は 1〜1024（(1024 + 1)^2 頂点 ≒ 105 万。描画の三角形が
//     200 万を超えると作り直しが重い）。チャンク数の上限との整合は Scene が見る。
//   * size は 1〜4000 m（描画距離 kFarPlane 2000 m の 2 倍まで）、height は
//     kTerrainMinHeight〜1000 m、pos は各軸 ±kPlacementMaxMeters。
//   * 表面は地面と同じ範囲（roughness kRoughnessMin〜1、metallic 0〜1）で、色は
//     各成分 0〜1。層の値（テクスチャ・法線・マスクのパス、タイル、粗さ・金属・
//     法線の強さ）は .terrain が持つので、Scene の sanitizeTerrainLayers が検査
//     する（タイルの範囲は地面と同じ kSurfaceTileMin〜kSurfaceTileMax、粗さ・
//     金属はここと同じ範囲）。
inline TerrainDesc clampTerrain(TerrainDesc t) {
    const TerrainDesc d;
    const auto cl = clampOrFallback;
    auto clf = [](float v, float fallback) {
        return clampFloatOrFallback(v, 0.0f, 1.0f, fallback);
    };
    if (!t.data.empty() && !isSafeName(t.data)) t.data.clear();
    t.guid = normalizedGuidHex(t.guid);
    t.size = cl(t.size, 1.0, 4000.0, d.size);
    t.resolution = t.resolution < 1 ? 1
                 : (t.resolution > kTerrainMaxResolution ? kTerrainMaxResolution
                                                         : t.resolution);
    t.height = cl(t.height, kTerrainMinHeight, 1000.0, d.height);
    t.position.x = cl(t.position.x, -kPlacementMaxMeters, kPlacementMaxMeters,
                      d.position.x);
    t.position.y = cl(t.position.y, -kPlacementMaxMeters, kPlacementMaxMeters,
                      d.position.y);
    t.position.z = cl(t.position.z, -kPlacementMaxMeters, kPlacementMaxMeters,
                      d.position.z);
    t.rotation = clampAngles(t.rotation);
    t.color.r = clf(t.color.r, d.color.r);
    t.color.g = clf(t.color.g, d.color.g);
    t.color.b = clf(t.color.b, d.color.b);
    t.roughness = cl(t.roughness, kRoughnessMin, 1.0, d.roughness);
    t.metallic = cl(t.metallic, 0.0, 1.0, d.metallic);
    return t;
}

// ノードの常識的な範囲。タイマーの下限が一番大事: 0 に近いと毎ステップ
// 発火して、繋いだアクション（力・色）が暴走する。
// 有限でない値（NaN と ±∞）は既定値（NodeDesc の初期値。種類で意味が変わる欄は
// その種類の「指定なし」の値）。
inline NodeDesc clampNode(NodeDesc n) {
    const NodeDesc d;
    const auto cl = clampOrFallback;
    n.x = cl(n.x, 0.0, 4000.0, d.x);
    n.y = cl(n.y, 0.0, 4000.0, d.y);
    if (n.target < -1) n.target = -1;
    if (n.other < -2) n.other = -2;
    // -2（何でも）は OnCollision の相手フィルタだけの語彙。CameraLookAt /
    // CameraBehind の other は相手のオブジェクト番号なので、-1（文脈の物）が下限。
    if ((n.kind == NodeKind::CameraLookAt || n.kind == NodeKind::CameraBehind) &&
        n.other < -1) {
        n.other = -1;
    }
    // 回り込みの遅れは 0（遅れなし）を許す。タイマーの下限は発火の暴走止め
    // なので、ここには当てはまらない。
    if (n.kind == NodeKind::CameraBehind) {
        n.seconds = cl(n.seconds, 0.0, 5.0, d.seconds);
    } else if (n.kind == NodeKind::LoadScene) {
        // フェードの秒数（暗くなるまで）。長すぎる暗転は止まったように見えるので 10 秒まで。
        n.seconds = cl(n.seconds, 0.05, 10.0, kSceneFadeSeconds);
    } else if (n.kind == NodeKind::PlayAnim) {
        n.seconds = cl(n.seconds, 0.0, kMaxAnimFadeSeconds, kAnimFadeSeconds);  // 0 = すぐ切り替える
    } else {
        n.seconds = cl(n.seconds, 0.05, 3600.0, d.seconds);
    }
    if (n.kind == NodeKind::CameraOrbit) {
        // 有限でない値は 0（指定なし）。vec の既定 (0, 5, 0) は ApplyImpulse のため。
        n.vec.x = cl(n.vec.x, 0.0, 60.0, 0.0);  // 距離（0 = マウス操作のまま）
        n.vec.y = cl(n.vec.y, 0.0, 75.0, 0.0);  // 仰角（0 = マウス操作のまま）
        n.vec.z = 0.0;
    }
    // 向きの範囲は下の OnCollision の判定より先に丸める（有限でない値を既定値に
    // してから「既定値のままか」を見る。有限の値は ±100 の丸めで 0 や 5 に
    // 変わらないので、判定の結果は前と同じ）。SetUiProp の vec は UI の位置・大きさ
    // （設計上の画素）なので広い範囲（性質の表の丸めは実行時に当てる）。
    const double vecLimit = n.kind == NodeKind::SetUiProp ? kUiNodeNumberLimit
                            : nodeIsCameraInput(n.kind)   ? 10000.0
                                                          : 100.0;
    n.vec.x = cl(n.vec.x, -vecLimit, vecLimit, d.vec.x);
    n.vec.y = cl(n.vec.y, -vecLimit, vecLimit, d.vec.y);
    n.vec.z = cl(n.vec.z, -vecLimit, vecLimit, d.vec.z);
    // UI の名前は名前の決まり（英数字と _ -）。文字の欄は上限で切る（字の途中で切らない）。
    // 不正な文字を取り除いて別の登録名に化けるのを防ぐ。
    if (n.kind == NodeKind::RunCommand && !wizengine::isSafeName(n.element)) n.element.clear();
    if (n.kind == NodeKind::OnKey) n.element = wizengine::normalizeKeyName(n.element);
    if (n.kind == NodeKind::OnPad) {
        n.element = toLowerAscii(n.element);
        if (wizengine::pad::indexOf(wizengine::pad::buttonNames(), n.element) < 0 && nodeAxis(n) < 0) n.element.clear();
    }
    if (n.kind == NodeKind::OnHand) {
        n.element = toLowerAscii(n.element);
        if (wizengine::pad::indexOf(wizengine::pad::handButtons(), n.element) < 0 && nodeAxis(n) < 0) n.element.clear();
        n.text = normalizeHandSide(n.text);
    }
    n.element = sanitizeSafeName(n.element);
    n.prop = sanitizeSafeName(n.prop);
    n.text.resize(utf8PrefixLength(n.text, kMaxNodeTextBytes));
    // マウスの入力のトリガー: ボタンは知っている名前だけ（ホイールにボタンは無い）、
    // 修飾キーは正規化した並び。
    if (nodeIsInput(n.kind)) {
        n.element = n.kind == NodeKind::OnMouseDrag
                        ? std::string(inputButtonName(inputButtonFromName(n.element)))
                        : std::string();
        n.text = normalizeInputKeys(n.text);
    }
    // 掴み・触れたトリガー: 受ける入力の種類（正規化した並び、空 = どれでも）。
    if (nodeHasGrabSource(n.kind)) n.text = normalizeGrabSource(n.text);
    if (n.kind == NodeKind::OnTouch) n.prop = normalizeTouchGesture(n.prop);
    if (n.kind == NodeKind::OnNear) n.prop = normalizeNearWhen(n.prop);
    if (n.kind == NodeKind::SetVar) n.prop = normalizeVarMode(n.prop);
    if (nodeIsButton(n.kind)) n.prop = nodeAxis(n) >= 0 ? "hold" : normalizePressWhen(n.prop);
    if (n.kind == NodeKind::AppControl) n.prop = normalizeAppControl(n.prop);
    // アニメーションのノード: クリップの名前は <part anim> と同じ長さで切る。
    if (nodeIsAnim(n.kind)) n.text.resize(utf8PrefixLength(n.text, kMaxPartAnimBytes));
    if (n.kind == NodeKind::PlayAnim) n.prop = normalizeAnimMode(n.prop);
    // OnCollision の vec は「求める接触の向き」（零 = 問わない）。NodeDesc の
    // 既定 (0, 5, 0) は ApplyImpulse のためのものなので、そのまま残すと作った
    // ばかりの衝突トリガーが「上から乗ったとき」だけになる。既定値のままなら
    // 零へ倒す（旧 JSON の衝突ノードもこれで従来どおり何でも拾う）。
    if (n.kind == NodeKind::OnCollision && n.vec.x == 0.0 && n.vec.y == 5.0 &&
        n.vec.z == 0.0) {
        n.vec = Vec3d{0.0, 0.0, 0.0};
    }
    // value の意味は種類ごと: SetFixed は 0/1、GrabPull は強さの倍率
    // （0 以下 = 既定の 1 倍）、SetLightIntensity はルーメン、LoadScene はフェードの有無、
    // PlayAnim は最初からやり直すか。
    if (n.kind == NodeKind::SetFixed || n.kind == NodeKind::SetVelocity ||
        n.kind == NodeKind::LoadScene || n.kind == NodeKind::PlayAnim) {
        // 有限でない値（NaN と ±∞）は既定値の 0（オフ）。
        const bool isOn = std::isfinite(n.value) && n.value != 0.0;
        n.value = isOn ? 1.0 : 0.0;
    } else if (n.kind == NodeKind::SetMotor) {
        n.value = cl(n.value, -1000000.0, 1000000.0, d.value);  // モータの目標値は負もある
    } else if (n.kind == NodeKind::GrabPull) {
        // 有限でない値は「0 以下」と同じ既定の 1 倍。
        n.value = n.value <= 0.0 ? 1.0 : cl(n.value, 0.1, 10.0, 1.0);
    } else if (n.kind == NodeKind::OnTouch) {
        n.value = cl(n.value, kMinTouchStrokeMeters, kMaxTouchStrokeMeters, kTouchStrokeMeters);
    } else if (n.kind == NodeKind::OnNear) {
        n.value = cl(n.value, kMinNearMeters, kMaxNearMeters, kNearMeters);
    } else if (n.kind == NodeKind::SetVar) {
        n.value = cl(n.value, -1.0e9, 1.0e9, d.value);
    } else if (n.kind == NodeKind::OnPad) {
        n.value = std::floor(cl(n.value, 0.0, double(wizengine::pad::kPads), 0.0));
    } else if (n.kind == NodeKind::CameraLookAt) {
        n.value = cl(n.value, -10.0, 10.0, d.value);  // 注視点の高さのずれ (m)
    } else if (n.kind == NodeKind::CameraBehind) {
        n.value = cl(n.value, -180.0, 180.0, d.value);  // 後ろからずらす角度（度）
    } else if (nodeIsCameraInput(n.kind)) {
        // 感度の倍率。0 = 1 倍（既定）、負 = 向きが逆。
        n.value = cl(n.value, -100.0, 100.0, d.value);
    } else if (n.kind == NodeKind::SetUiProp) {
        // 負もある（位置など）。性質の表の範囲へは実行時に丸める。
        n.value = cl(n.value, -kUiNodeNumberLimit, kUiNodeNumberLimit, d.value);
    } else {
        n.value = cl(n.value, 0.0, 10000000.0, d.value);
    }
    return n;
}

}  // namespace editor
}  // namespace wizengine
