#pragma once

// ---- 布 1 枚の動力学（Chrono の FEA）-------------------------------------------
// 一辺を留めて垂らす布（カーテン・旗）を、Chrono の三角形の薄板シェル要素
// （ChElementShellBST + Kirchhoff 材料）の格子として解く。**布 1 枚が Chrono の系 1 つ**
// （ChSystemSMC。主の物理の系 = PhysicsWorld とは別）で、付け先の座標系（布のローカル）で
// 解く: 留めた節点は動かさず、付け先の加速度は「実効重力」として呼び手が渡す。
//
//   なぜ主の系に入れないか … 剛性行列のある FEA は主の系のソルバを ADMM に替える必要が
//     あり（bb は例外、apgd / psor は剛性を黙って無視）、接触の多いシーンの速さが崩れる。
//     布は剛体へ力を返さない見た目の物なので、別の系にしてワーカースレッドで並行に回す
//     （components/ClothComponent）。
//   なぜ付け先の座標系か … 留めた節点を毎ステップ動かすと、線形化した陰解法（1 回の
//     ニュートン反復）が留めた辺の要素の大きなひずみを解ききれず、粗い刻みで暴れた
//     （単体のベンチマークで確認）。慣性力を体積力として与えれば荷重は滑らか。
//
// 布のローカル座標: 原点 = 上の辺の中央、+X = 幅、-Y = 垂れる向き、+Z = 表。
// 節点の並びは iy * (nx + 1) + ix（iy = 0 が上の辺、ix = 0 が -X の端）。
//
// 時間積分は線形化した陰的オイラー + 疎行列の直接法（SparseLU）。BST 要素の剛性行列は
// Chrono が数値微分で作るので、重さは要素の数にほぼ比例する（8 × 14 分割 = 224 要素で
// 1 ステップ 約 5 ms、1 コア）。布は圧縮されると幾何剛性が負になって不安定になるので、
// 刻みは「布を伝わる波が 1 刻みに進む格子の数」と「揺れの加速度（disturbance）」の 2 つで
// 頭打ちにして分割する（揺れが強い間だけ細かくなる）。節点の速さも頭打ちにし、それでも
// 壊れたら静止形状へ戻す（step が false を返す）。
//
// 越えない面（ClothSpec::planes）は速度の段階で扱う（面へ向かう速度を消す）。位置を直接
// 戻すと伸びにくい膜にひずみが入り、布が暴れる。
//
// Chrono の型はヘッダに出さない（pimpl）。1 つの ClothSim を同時に触るのは 1 スレッドだけ。

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "core/Vec3d.h"

namespace wizengine {
namespace physics {

struct ClothSpec {
    double width = 1.0;      // m
    double height = 2.0;     // m
    int nx = 8;              // 分割（横）
    int ny = 14;             // 分割（縦）
    int pin = 0;             // 0 = 上の辺の全部、1 = 上の 2 つの角、2 = 留めない
    double density = 0.3;    // 面密度 kg/m²
    double stretch = 1000.0; // 伸びの剛性 N/m（ヤング率 × 厚み）
    double bend = 1.0e-4;    // 曲げの剛性 N·m
    double damping = 0.01;   // 剛性に比例する減衰 s
    double drag = 1.0;       // 空気抵抗の倍率
    double margin = 0.01;    // 面から浮かせる距離 m
    // 越えない面（布のローカル。normal は単位ベクトルで、布はその向く側に留まる）。
    struct Plane {
        Vec3d point;
        Vec3d normal;
    };
    std::vector<Plane> planes;
};

class ClothSim {
public:
    // このビルドの Chrono に布の要素（FEA の BST シェルと直接法ソルバ）があるか。
    static bool available();

    explicit ClothSim(const ClothSpec& spec);
    ~ClothSim();
    ClothSim(const ClothSim&) = delete;
    ClothSim& operator=(const ClothSim&) = delete;

    // 作れたか（available() が false・Chrono の例外なら false。error() に理由）。
    bool valid() const;
    const std::string& error() const;

    std::size_t nodeCount() const;
    // 静止形状（平らに垂れた設計の形）へ戻す。
    void reset();
    // 実効重力 gravity（布のローカル、m/s²）で dt 秒進める。disturbance = 付け先の加速度の
    // 大きさ (m/s²)。刻みは安定の条件に合わせて中で分ける。壊れたら（有限でない・飛び散った）
    // 静止形状へ戻して false。
    bool step(double dt, const Vec3d& gravity, double disturbance);
    // いまの節点の位置（布のローカル）。reset / step の後に読む。
    const std::vector<Vec3d>& positions() const;
    // dt を何回に分けて解くか（計測の表示用）。
    int substepsFor(double dt, double disturbance = 0.0) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace physics
}  // namespace wizengine
