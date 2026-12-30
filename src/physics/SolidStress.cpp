#include "physics/SolidStress.h"

#include <chrono/fea/ChElementHexaCorot_8.h>
#include <chrono/fea/ChNodeFEAxyz.h>
#include <Eigen/SparseCholesky>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace wizengine::physics {
struct SolidSolver::Data {
    SolidCase model;
    Eigen::SimplicialLDLT<Eigen::SparseMatrix<double>> factor;
    Eigen::MatrixXd stress;
    std::vector<std::array<int,8>> cells;
    int axis, fixed, dofs = 0;
    std::vector<int> offsets;

    int node(int x, int y, int z) const {
        const auto& n = model.divisions;
        return offsets[x + (n[0]+1)*(y + (n[1]+1)*z)];
    }
};

SolidSolver::~SolidSolver() = default;

SolidSolver::SolidSolver(const SolidCase& c) : data_(std::make_unique<Data>()) {
    using namespace chrono;
    using namespace chrono::fea;
    auto& d = *data_;
    d.model = c;
    const auto& n = c.divisions;
    if (c.fixedFace < -3 || c.fixedFace > 3 || !c.fixedFace ||
        !(c.youngGPa >= 0.001 && c.youngGPa <= 2000 && c.poisson >= 0 && c.poisson <= 0.49))
        throw std::invalid_argument("invalid material or support");
    for (int i = 0; i < 3; ++i)
        if (n[i] < 2 || n[i] > 64 || !(c.size[i] >= 1e-4 && c.size[i] <= 1000))
            throw std::invalid_argument("invalid mesh");
    if (n[0]*n[1]*n[2] > 768) throw std::invalid_argument("mesh too large");
    d.axis = std::abs(c.fixedFace)-1;
    d.fixed = c.fixedFace < 0 ? 0 : n[d.axis];

    // 同じ向き・同じ寸法の六面体なので、Chrono の要素剛性と中心の D B は共通。
    auto material = chrono_types::make_shared<ChContinuumElastic>();
    material->SetYoungModulus(c.youngGPa*1e9);
    material->SetPoissonRatio(c.poisson);
    const auto vertex = [&](int x, int y, int z) {
        return chrono_types::make_shared<ChNodeFEAxyz>(
            ChVector3d(c.size[0]*x/n[0], c.size[1]*y/n[1], c.size[2]*z/n[2]));
    };
    ChElementHexaCorot_8 cell;
    cell.SetNodes(vertex(0,0,0), vertex(1,0,0), vertex(1,1,0), vertex(0,1,0),
                  vertex(0,0,1), vertex(1,0,1), vertex(1,1,1), vertex(0,1,1));
    cell.SetMaterial(material);
    cell.ComputeStiffnessMatrix();
    const auto& K = cell.GetStiffnessMatrix();
    ChMatrixDynamic<> B(6,24);
    double det = 0;
    cell.ComputeMatrB(B,0,0,0,det);
    d.stress = (material->GetStressStrainMatrix()*B)*1e-6;

    // 完全固定面は未知数から外す。自由な節点には連続する XYZ の3自由度。
    for (int z=0; z<=n[2]; ++z)
    for (int y=0; y<=n[1]; ++y)
    for (int x=0; x<=n[0]; ++x) {
        const int p[] = {x,y,z};
        const bool fixed = p[d.axis] == d.fixed;
        d.offsets.push_back(fixed ? -1 : d.dofs);
        if (!fixed) d.dofs += 3;
    }
    std::vector<Eigen::Triplet<double>> entries;
    entries.reserve(n[0]*n[1]*n[2]*300);
    for (int z=0; z<n[2]; ++z)
    for (int y=0; y<n[1]; ++y)
    for (int x=0; x<n[0]; ++x) {
        const std::array<int,8> ids = {
            d.node(x,y,z), d.node(x+1,y,z), d.node(x+1,y+1,z), d.node(x,y+1,z),
            d.node(x,y,z+1), d.node(x+1,y,z+1), d.node(x+1,y+1,z+1), d.node(x,y+1,z+1)};
        d.cells.push_back(ids);
        for (int i=0; i<24; ++i) {
            if (ids[i/3]<0) continue;
            const int row = ids[i/3]+i%3;
            for (int j=0; j<24; ++j) {
                const int col = ids[j/3]+j%3;
                if (ids[j/3]>=0 && col<=row) entries.emplace_back(row,col,K(i,j));
            }
        }
    }
    Eigen::SparseMatrix<double> matrix(d.dofs,d.dofs);
    matrix.setFromTriplets(entries.begin(),entries.end());
    d.factor.compute(matrix);
    if (d.factor.info()!=Eigen::Success || d.factor.vectorD().minCoeff()<=0)
        throw std::runtime_error("solid stiffness factorization failed");
}

SolidResult SolidSolver::solve(const std::array<double,3>& point, const std::array<double,3>& force,
                               const std::array<double,3>& torque) const {
    const auto& d = *data_;
    const auto& n = d.model.divisions;
    const auto& size = d.model.size;
    const int a=d.axis, u=(a+1)%3, v=(a+2)%3;
    const Eigen::Vector3d f(force.data()), t(torque.data()), p(point.data());
    if (!f.allFinite() || !t.allFinite() || !p.allFinite()) throw std::runtime_error("invalid wrench");
    // 作用点を挟む二つの断面に補間。偏心分は断面中心まわりのモーメントへ移す。
    const double pos = std::clamp((p[a]/size[a]+0.5)*n[a],0.0,double(n[a]));
    if (std::abs(pos-d.fixed)<1e-6) throw std::invalid_argument("load on fixed face");
    Eigen::Vector3d offset = p;
    offset[a] -= (pos/n[a]-0.5)*size[a];
    const Eigen::Vector3d moment = t + offset.cross(f);
    // 台形則の重み付き二次モーメント。力の総和と偶力が格子数に依存しない。
    const auto variance = [&](int i) { return size[i]*size[i]*(1+2.0/(n[i]*n[i]))/12; };
    const double uu=variance(u), vv=variance(v);
    Eigen::VectorXd rhs = Eigen::VectorXd::Zero(d.dofs);
    for (int plane=int(pos); plane<=std::min(int(pos)+1,n[a]); ++plane) {
        const double share = 1-std::abs(pos-plane);
        if (share<=0 || plane==d.fixed) continue;
        for (int i=0; i<=n[u]; ++i)
        for (int j=0; j<=n[v]; ++j) {
            int q[3];
            q[a]=plane; q[u]=i; q[v]=j;
            const double du=size[u]*(double(i)/n[u]-0.5), dv=size[v]*(double(j)/n[v]-0.5);
            Eigen::Vector3d load=f;
            load[a] += moment[u]*dv/vv - moment[v]*du/uu;
            load[u] -= moment[a]*dv/(uu+vv);
            load[v] += moment[a]*du/(uu+vv);
            const double w=(i==0 || i==n[u] ? .5 : 1)*(j==0 || j==n[v] ? .5 : 1);
            rhs.segment<3>(d.node(q[0],q[1],q[2])) += load*(share*w/(n[u]*n[v]));
        }
    }
    const Eigen::VectorXd x = d.factor.solve(rhs);
    if (!x.allFinite()) throw std::runtime_error("invalid displacement");
    SolidResult result;
    for (int i=0; i<x.size(); i+=3)
        result.maxMM=std::max(result.maxMM,x.segment<3>(i).norm()*1000);
    result.mpa.reserve(d.cells.size());
    for (const auto& ids : d.cells) {
        Eigen::Matrix<double,24,1> local = Eigen::Matrix<double,24,1>::Zero();
        for (int i=0; i<8; ++i)
            if (ids[i]>=0) local.segment<3>(3*i)=x.segment<3>(ids[i]);
        const chrono::ChStressTensor<> stress(d.stress*local);
        const double mpa=stress.GetEquivalentVonMises();
        if (!std::isfinite(mpa)) throw std::runtime_error("invalid stress");
        result.mpa.push_back(mpa);
    }
    return result;
}
}
