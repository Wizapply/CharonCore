#pragma once

#include <array>
#include <memory>
#include <vector>

namespace wizengine::physics {
struct SolidCase {
    std::array<double, 3> size;  // ローカル座標、m
    std::array<int, 3> divisions;
    int fixedFace;  // -1 = -X、+2 = +Y など
    double youngGPa, poisson;
};

struct SolidResult {
    std::vector<double> mpa;  // 各要素の中心、X が最速
    double maxMM = 0;
};

// 物理スレッド限定。同じ格子・材料・支持条件なら分解済みの剛性行列を使う。
class SolidSolver {
public:
    explicit SolidSolver(const SolidCase& c);
    ~SolidSolver();
    SolidResult solve(const std::array<double,3>& point, const std::array<double,3>& force,
                      const std::array<double,3>& torque) const;
private:
    struct Data;
    std::unique_ptr<Data> data_;
};
}
