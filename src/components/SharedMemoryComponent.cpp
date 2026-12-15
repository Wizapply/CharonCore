// 共有メモリの係（SharedMemoryComponent.h の冒頭が全体）。
#include "components/SharedMemoryComponent.h"

#include "core/Log.h"
#include "core/Versions.h"
#include "physics/PhysicsWorld.h"
#include "scene/GameObject.h"
#include "scene/Scene.h"

namespace shm = wizengine::shm;

SharedMemoryComponent::SharedMemoryComponent(const shm::ShmOptions& options) {
    shm::ShmOptions opt = options;
    if (opt.producer.empty()) {
        opt.producer = std::string(wizengine::productName()) + " " + wizengine::engineVersion();
    }
    table_ = shm::ShmTable::create(opt, error_);
    if (table_) {
        LOGI("shm", "shared memory \"%s\": %zu bytes, %u channels, %u bodies", table_->name().c_str(),
             table_->bytes(), table_->channelCapacity(), table_->bodyCapacity());
    } else {
        LOGW("shm", "shared memory \"%s\" is off: %s", opt.name.c_str(), error_.c_str());
    }
}

SharedMemoryComponent::~SharedMemoryComponent() = default;

void SharedMemoryComponent::onPhysicsStep(Scene& scene, double dt) {
    (void)dt;
    snapshot(scene);
}

void SharedMemoryComponent::onPhysicsPassEnd(Scene& scene) { publish(scene); }

void SharedMemoryComponent::onEditorStep(Scene& scene, double dt) {
    (void)dt;
    snapshot(scene);
    publish(scene);
}

void SharedMemoryComponent::snapshot(Scene& scene) {
    if (!table_) return;
    shm::ChannelSnapshot info;
    info.step = step_.fetch_add(1, std::memory_order_relaxed) + 1;
    info.simTime = scene.physicsSimTime();
    info.generation = scene.runGeneration();
    info.mode = scene.mode() == wizengine::editor::AppMode::Simulate ? shm::kModeSimulate
                                                                     : shm::kModeEditor;
    table_->publishSnapshot(info);
}

void SharedMemoryComponent::publish(Scene& scene) {
    if (!table_) return;
    shm::FrameInfo info;
    info.frame = ++frame_;
    info.simTime = scene.physicsSimTime();
    info.generation = scene.runGeneration();
    info.mode = scene.mode() == wizengine::editor::AppMode::Simulate ? shm::kModeSimulate
                                                                     : shm::kModeEditor;
    info.scene = scene.editor().sceneFile();

    // 物の状態（PHYSICS スレッドなのでオブジェクト一覧はロック無しで読める）。
    bodies_.clear();
    const std::size_t cap = table_->bodyCapacity();
    PhysicsWorld& physics = scene.physics();
    for (std::size_t i = 0; i < scene.objectCount() && bodies_.size() < cap; ++i) {
        const GameObject& o = scene.object(i);
        if (!o.alive || o.physId == GameObject::kInvalidId) continue;
        shm::BodyRecord r;
        r.name = o.desc.name;
        r.index = std::int32_t(i);
        r.flags = (o.desc.fixed ? shm::kBodyFixed : 0u) | (o.desc.kinematic ? shm::kBodyKinematic : 0u);
        const BodyTransform t = physics.bodyTransform(o.physId);
        r.p[0] = t.px;
        r.p[1] = t.py;
        r.p[2] = t.pz;
        r.q[0] = t.qw;
        r.q[1] = t.qx;
        r.q[2] = t.qy;
        r.q[3] = t.qz;
        const auto v = physics.bodyVelocity(o.physId);
        const auto w = physics.bodyAngularVelocity(o.physId);
        r.v[0] = v.x();
        r.v[1] = v.y();
        r.v[2] = v.z();
        r.w[0] = w.x();
        r.w[1] = w.y();
        r.w[2] = w.z();
        bodies_.push_back(std::move(r));
    }
    table_->publishFrame(info, bodies_);
    published_.store(std::uint32_t(bodies_.size()), std::memory_order_relaxed);
}

nlohmann::json SharedMemoryComponent::statsJson() const {
    nlohmann::json j;
    if (!table_) {
        j["enabled"] = false;
        j["error"] = error_;
        return j;
    }
    j["enabled"] = true;
    j["name"] = table_->name();
    j["bytes"] = table_->bytes();
    j["channels"] = table_->channelCount();
    j["channelCapacity"] = table_->channelCapacity();
    j["bodies"] = published_.load(std::memory_order_relaxed);
    j["bodyCapacity"] = table_->bodyCapacity();
    j["heartbeat"] = table_->heartbeat();
    j["snapshots"] = step_.load(std::memory_order_relaxed);
    return j;
}
