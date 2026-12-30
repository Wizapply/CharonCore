// 直方体1個の準静的な応力表示。解析条件は実行時だけ持ち、文書には書かない。
#include "scene/SceneInternal.h"

using namespace scene_detail;

void Scene::configureSolid(const nlohmann::json& a) {
    if (ed::jsonBool(a,"off",false)) {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        solid_ = {};
        return;
    }
    SolidMonitor s;
    s.index = ed::jsonInt(a,"index",-1);
    if (s.index<0 || std::size_t(s.index)>=boxes_.size() || !boxes_[s.index].alive) return;
    const auto& body = boxes_[s.index].desc;
    if (body.shape!=ed::ShapeKind::Box || body.hasSoft) return;
    s.joint = ed::jsonInt(a,"joint",-2);
    if (s.joint < -1) return;
    if (s.joint>=0) {
        const auto joints=editor_.joints();
        if (std::size_t(s.joint)>=joints.size()) return;
        s.first = joints[s.joint].bodyA==s.index;
        if (!s.first && joints[s.joint].bodyB!=s.index) return;
    }
    s.force = {ed::jsonNumber(a,"fx",0),ed::jsonNumber(a,"fy",0),ed::jsonNumber(a,"fz",0)};
    for (double f : s.force) if (!(std::abs(f)<=1e9)) return;
    s.limit = ed::jsonNumber(a,"limit",0);
    const double yieldMPa=ed::jsonNumber(a,"yieldMPa",0);
    if (!(yieldMPa>=0 && yieldMPa<=1e6)) return;
    const int hz=ed::jsonInt(a,"hz",10);
    if (!(s.limit>=0 && s.limit<=1e9) || hz<1 || hz>30) return;
    s.period=1.0/hz;
    s.model = {{body.size.x,body.size.y,body.size.z},
               {ed::jsonInt(a,"nx",0),ed::jsonInt(a,"ny",0),ed::jsonInt(a,"nz",0)},
               ed::jsonInt(a,"face",0),ed::jsonNumber(a,"youngGPa",0),ed::jsonNumber(a,"poisson",-1)};
    const auto& n=s.model.divisions;
    for (int count : n) if (count<2 || count>64) return;
    if (n[0]*n[1]*n[2]>768 || s.model.fixedFace < -3 || s.model.fixedFace > 3 ||
        !(s.model.youngGPa>=.001 && s.model.youngGPa<=2000 &&
          s.model.poisson>=0 && s.model.poisson<=.49)) return;
    s.info={{"index",s.index},{"joint",s.joint},{"face",s.model.fixedFace},{"hz",hz},
            {"limit",s.limit},{"yieldMPa",yieldMPa},{"divisions",n},{"force",s.force},
            {"youngGPa",s.model.youngGPa},{"poisson",s.model.poisson}};
    std::lock_guard<std::mutex> lk(objectsMutex_);
    solid_=std::move(s);
}

void Scene::resetSolid() {
    if (solid_.index<0) return;
    std::lock_guard<std::mutex> lk(objectsMutex_);
    solid_.next=0;
    solid_.values={};
    solid_.info.erase("sample");
    solid_.info.erase("error");
    solid_.support=0;
    solid_.solver.reset();
}

void Scene::updateSolid() {
    auto& s=solid_;
    if (simClock_+1e-9<s.next || editor_.isEditor()) return;
    s.next=std::max(s.next+s.period,simClock_+s.period*.5);
    const auto fail=[&](const char* why) {
        std::lock_guard<std::mutex> lk(objectsMutex_);
        s.values={};
        s.info.erase("sample");
        s.info["error"]=why;
    };
    const auto& obj=boxes_[s.index];
    if (!obj.alive || obj.desc.shape!=ed::ShapeKind::Box || obj.desc.hasSoft ||
        obj.physId==GameObject::kInvalidId) return fail("直方体の剛体を選択してください");
    const auto& b=obj.desc.size;
    const std::array<double,3> size{b.x,b.y,b.z};
    std::array<double,3> force=s.force, point{}, torque{};
    if (s.joint>=0) {
        if (std::size_t(s.joint)>=jointPhysIds_.size()) return fail("ジョイントを再選択してください");
        const auto id=jointPhysIds_[s.joint];
        JointWrench w;
        if (id==PhysicsWorld::kInvalidJoint || !physics_.jointWrench(id,s.first,w))
            return fail("反力を取得できません（切断・無効・非対応）");
        const auto pose=physics_.bodyTransform(obj.physId);
        const chrono::ChQuaternion<> rot(pose.qw,pose.qx,pose.qy,pose.qz);
        const auto local=[&](const chrono::ChVector3d& world) {
            const auto v=rot.RotateBack(world);
            return std::array<double,3>{v.x(),v.y(),v.z()};
        };
        point=local(w.point-chronoPos(pose));
        force=local(w.force);
        torque=local(w.torque);
    }
    if (size!=s.model.size) {
        s.model.size=size;
        s.solver.reset();
        s.support=0;
    }
    if (!s.support) {
        // 自動は取付点の最も近い面の反対側を固定。動作中の微小なずれでは変えない。
        int axis=0;
        for (int i=1; i<3; ++i)
            if (s.joint<0 ? size[i]>size[axis] :
                std::abs(point[i])/size[i]>std::abs(point[axis])/size[axis]) axis=i;
        s.support=s.model.fixedFace ? s.model.fixedFace : (point[axis]<0 ? 1 : -1)*(axis+1);
    }
    const int axis=std::abs(s.support)-1;
    if (s.joint<0) point[axis]=(s.support<0 ? .5 : -.5)*size[axis];
    if (point[axis]*(s.support<0 ? -1 : 1) >= .499999*size[axis])
        return fail("荷重点が固定面にあります。固定面を変更してください");
    try {
        if (!s.solver) {
            auto model=s.model;
            model.fixedFace=s.support;
            s.solver=std::make_unique<wizengine::physics::SolidSolver>(model);
        }
        auto values=s.solver->solve(point,force,torque);
        const auto range=std::minmax_element(values.mpa.begin(),values.mpa.end());
        const double max=*range.second, scale=s.limit>0 ? s.limit : max;
        nlohmann::json sample={{"time",simClock_-poseTimeBase_},{"support",s.support},
            {"force",force},{"torque",torque},{"min",*range.first},{"max",max},
            {"scale",scale},{"maxMM",values.maxMM}};
        std::lock_guard<std::mutex> lk(objectsMutex_);
        s.info.erase("error");
        s.info["sample"]=std::move(sample);
        s.values=std::move(values);
        s.scale=scale;
        ++solidRevision_;
    } catch (const std::exception& e) {
        LOGW("physics","solid analysis: %s",e.what());
        fail("計算できません。寸法と解析条件を確認し、再適用してください");
        s.next=std::numeric_limits<double>::infinity();
    }
}

// RENDER 専用。色の更新時だけ表面を転送し、姿勢は毎フレーム剛体と同じ補間値を使用。
void Scene::syncSolid() {
    using namespace filament::math;
    const auto& s=solid_;
    const auto k=std::size_t(s.index);
    if (s.index<0 || s.values.mpa.empty() || k>=renderPoses_.size() ||
        !boxes_[k].alive || boxes_[k].desc.shape!=ed::ShapeKind::Box ||
        (k<renderHidden_.size() && renderHidden_[k]) || editor_.isEditor()) {
        if (solidVisible_) renderer_.setOverlayMesh(solidOverlay_,{},{},{});
        solidVisible_=false;
        return;
    }
    if (!solidVisible_ || drawnSolidRevision_!=solidRevision_) {
        if (solidOverlay_==GameObject::kInvalidId) solidOverlay_=renderer_.addOverlayMesh();
        const float4 ramp[]={{.02f,.08f,1,1},{0,.7f,1,1},{0,.9f,.19f,1},{1,.72f,0,1},{1,.01f,.005f,1}};
        const auto& n=s.model.divisions;
        std::vector<float3> verts;
        std::vector<float4> colors;
        std::vector<uint16_t> indices;
        for (int a=0; a<3; ++a) {
            const int u=(a+1)%3,v=(a+2)%3;
            for (int side=0; side<2; ++side)
            for (int i=0; i<n[u]; ++i)
            for (int j=0; j<n[v]; ++j) {
                int p[3];
                p[a]=side*(n[a]-1); p[u]=i; p[v]=j;
                const double mpa=s.values.mpa[p[0]+n[0]*(p[1]+n[1]*p[2])];
                const float t=s.scale>0 ? float(4*std::min(1.0,mpa/s.scale)) : 0;
                const int stop=std::min(3,int(t));
                const auto color=ramp[stop]+(ramp[stop+1]-ramp[stop])*(t-stop);
                const auto base=verts.size();
                for (int q=0; q<4; ++q) {
                    float3 pos;
                    pos[a]=side-.5f;
                    pos[u]=float(i+(q&1))/n[u]-.5f;
                    pos[v]=float(j+(q>>1))/n[v]-.5f;
                    verts.push_back(pos);
                    colors.push_back(color);
                }
                for (int q : {0,1,2,2,1,3}) indices.push_back(uint16_t(base+q));
            }
        }
        renderer_.setOverlayMesh(solidOverlay_,verts,colors,indices);
        drawnSolidRevision_=solidRevision_;
        solidVisible_=true;
    }
    const auto& size=boxes_[k].desc.size;
    const float3 scale{float(size.x),float(size.y),float(size.z)};
    renderer_.placeSolidOverlay(solidOverlay_,toFilament(renderPoses_[k])*mat4f::scaling(scale*1.002f));
}
