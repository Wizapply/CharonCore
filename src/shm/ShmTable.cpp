// 共有メモリの表（ShmTable.h / ShmLayout.h の冒頭が全体）。
#include "shm/ShmTable.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>

namespace wizengine {
namespace shm {

namespace {

constexpr std::uint32_t kMaxChannels = 65536;
constexpr std::uint32_t kMaxBodies = 100000;

// 固定長の文字の欄へ（終端の 0 を必ず残す）。
void copyName(char* dst, std::size_t cap, const std::string& s) {
    std::memset(dst, 0, cap);
    std::memcpy(dst, s.data(), std::min(s.size(), cap - 1));
}

std::string readName(const char* src, std::size_t cap) {
    std::size_t n = 0;
    while (n < cap && src[n] != '\0') ++n;
    return std::string(src, n);
}

double fromBits(std::uint64_t b) {
    double v;
    std::memcpy(&v, &b, sizeof v);
    return v;
}

std::uint64_t toBits(double v) {
    std::uint64_t b;
    std::memcpy(&b, &v, sizeof b);
    return b;
}

}  // namespace

bool validChannelName(const std::string& name, std::string* error) {
    if (name.empty() || name.size() >= kNameBytes) {
        if (error) *error = "channel name must be 1-" + std::to_string(kNameBytes - 1) + " bytes";
        return false;
    }
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.' || c == ':' || c == '/';
        if (!ok) {
            if (error) {
                *error = "channel name \"" + name +
                         "\" may only use letters, digits and _ - . : /";
            }
            return false;
        }
    }
    return true;
}

std::unique_ptr<ShmTable> ShmTable::create(const ShmOptions& opt, std::string& error) {
    const std::uint32_t channels = std::clamp<std::uint32_t>(opt.channels, 1, kMaxChannels);
    const std::uint32_t bodies = std::min(opt.bodies, kMaxBodies);
    const ShmGeometry g = shmGeometry(channels, bodies);

    std::unique_ptr<ShmTable> t(new ShmTable());
    bool existed = false;
    if (!t->mem_.create(opt.name, std::size_t(g.totalSize), existed, error)) return nullptr;
    ShmHeader* h = t->header();
    const std::uint64_t self = currentProcessId();

    std::uint32_t epoch = 0;
    if (existed && std::memcmp(h->magic, kMagic, sizeof kMagic) == 0) {
        // 前の持ち主が生きていれば使わない（同じ名前でエンジンを 2 つ動かすと表を奪い合う）。
        if (h->ownerAlive.load(std::memory_order_acquire) != 0 && h->ownerPid != self &&
            processAlive(h->ownerPid)) {
            error = "shared memory \"" + opt.name + "\" is already used by process " +
                    std::to_string(h->ownerPid) +
                    " (another engine? set sharedMemory.name to a different name)";
            t->mem_.close(false);
            return nullptr;
        }
        epoch = h->epoch.load(std::memory_order_relaxed) + 1;
    } else {
        // 新しい領域（POSIX で前の名前を消した後など）。開いたままの古い読み手と取り違え
        // ないよう、前と重なりにくい値から始める。
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        epoch = std::uint32_t(std::uint64_t(now) ^ (self * 2654435761u));
    }
    if (epoch == 0) epoch = 1;

    // 開いている読み手がいても壊れた中途の状態を見せないよう、まず「持ち主なし」にして
    // から中身を作り、最後に持ち主ありへ戻す（読み手は ownerAlive / epoch で開き直す）。
    h->ownerAlive.store(0, std::memory_order_release);
    std::memset(static_cast<char*>(t->mem_.data()) + g.channelOffset, 0,
                std::size_t(g.totalSize - g.channelOffset));
    std::memcpy(h->magic, kMagic, sizeof kMagic);
    h->layoutVersion = kLayoutVersion;
    h->headerSize = sizeof(ShmHeader);
    h->totalSize = g.totalSize;
    h->channelOffset = g.channelOffset;
    h->channelCapacity = channels;
    h->channelSize = sizeof(ShmChannel);
    h->snapshotOffset = g.snapshotOffset;
    h->frameOffset = g.frameOffset;
    h->bodyCapacity = bodies;
    h->bodySize = sizeof(ShmBody);
    h->ownerPid = self;
    h->channelCount.store(0, std::memory_order_relaxed);
    h->createLock.store(0, std::memory_order_relaxed);
    h->heartbeat.store(0, std::memory_order_relaxed);
    copyName(h->producer, sizeof h->producer, opt.producer);
    std::memset(h->reserved, 0, sizeof h->reserved);
    h->epoch.store(epoch, std::memory_order_relaxed);
    h->ownerAlive.store(1, std::memory_order_release);

    t->owner_ = true;
    t->epoch_ = epoch;
    t->channelCap_ = channels;
    t->bodyCap_ = bodies;
    return t;
}

std::unique_ptr<ShmTable> ShmTable::open(const std::string& name, std::string& error) {
    std::unique_ptr<ShmTable> t(new ShmTable());
    if (!t->mem_.open(name, error)) return nullptr;
    const ShmHeader* h = t->header();
    const std::size_t size = t->mem_.size();
    if (size < sizeof(ShmHeader) || std::memcmp(h->magic, kMagic, sizeof kMagic) != 0) {
        error = "shared memory \"" + name + "\" is not a Charon table (not initialized yet?)";
        return nullptr;
    }
    if (h->layoutVersion != kLayoutVersion || h->headerSize != sizeof(ShmHeader) ||
        h->channelSize != sizeof(ShmChannel) || h->bodySize != sizeof(ShmBody)) {
        error = "shared memory \"" + name + "\" has layout version " +
                std::to_string(h->layoutVersion) + ", this program understands " +
                std::to_string(kLayoutVersion);
        return nullptr;
    }
    const ShmGeometry g = shmGeometry(h->channelCapacity, h->bodyCapacity);
    if (h->channelCapacity == 0 || h->channelCapacity > kMaxChannels || h->bodyCapacity > kMaxBodies ||
        g.channelOffset != h->channelOffset || g.snapshotOffset != h->snapshotOffset ||
        g.frameOffset != h->frameOffset ||
        g.totalSize != h->totalSize || h->totalSize > size) {
        error = "shared memory \"" + name + "\" has an inconsistent header";
        return nullptr;
    }
    t->owner_ = false;
    t->epoch_ = h->epoch.load(std::memory_order_acquire);
    t->channelCap_ = h->channelCapacity;
    t->bodyCap_ = h->bodyCapacity;
    return t;
}

ShmTable::~ShmTable() {
    if (owner_ && mem_.valid()) {
        header()->ownerAlive.store(0, std::memory_order_release);
        mem_.close(true);
    } else {
        mem_.close(false);
    }
}

ShmChannel* ShmTable::slot(int i) const {
    return reinterpret_cast<ShmChannel*>(static_cast<char*>(mem_.data()) + header()->channelOffset) + i;
}

ShmFrame* ShmTable::frame() const {
    return reinterpret_cast<ShmFrame*>(static_cast<char*>(mem_.data()) + header()->frameOffset);
}

ShmSnapshot* ShmTable::snapshot() const {
    return reinterpret_cast<ShmSnapshot*>(static_cast<char*>(mem_.data()) + header()->snapshotOffset);
}

ShmBody* ShmTable::body(std::uint32_t i) const {
    return reinterpret_cast<ShmBody*>(reinterpret_cast<char*>(frame()) + sizeof(ShmFrame)) + i;
}

std::uint32_t ShmTable::channelCount() const {
    return std::min(header()->channelCount.load(std::memory_order_acquire), channelCap_);
}

bool ShmTable::ownerAlive() const {
    // 印だけでなくプロセスも見る: 強制終了・異常終了したエンジンは印を下ろせない。
    if (header()->ownerAlive.load(std::memory_order_acquire) == 0) return false;
    return owner_ || processAlive(header()->ownerPid);
}

bool ShmTable::stale() const {
    if (owner_) return false;
    return !ownerAlive() || header()->epoch.load(std::memory_order_acquire) != epoch_;
}

std::uint64_t ShmTable::heartbeat() const {
    return header()->heartbeat.load(std::memory_order_acquire);
}

bool ShmTable::lockCreate() {
    auto& lock = header()->createLock;
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        std::uint32_t expect = 0;
        if (lock.compare_exchange_weak(expect, 1, std::memory_order_acquire)) return true;
        // 持ったまま死んだ相手からは奪う（作る間は数 µs しか持たない）。
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(200)) {
            lock.store(1, std::memory_order_release);  // store に acquire は渡せない
            return true;
        }
        std::this_thread::yield();
    }
}

void ShmTable::unlockCreate() { header()->createLock.store(0, std::memory_order_release); }

int ShmTable::findLocked(const std::string& name, std::uint32_t count) const {
    for (std::uint32_t i = 0; i < count; ++i) {
        const ShmChannel* c = slot(int(i));
        if (c->state.load(std::memory_order_acquire) != kReady) continue;
        if (std::strncmp(c->name, name.c_str(), kNameBytes) == 0) return int(i);
    }
    return -1;
}

int ShmTable::channel(const std::string& name, bool create, std::string* error) {
    if (!validChannelName(name, error)) return -1;
    if (const int found = findLocked(name, channelCount()); found >= 0) return found;
    if (!create) {
        if (error) *error = "no channel \"" + name + "\"";
        return -1;
    }
    lockCreate();
    const std::uint32_t count = channelCount();
    int found = findLocked(name, count);  // 待っている間に他が作ったかもしれない
    if (found < 0) {
        if (count >= channelCap_) {
            unlockCreate();
            if (error) {
                *error = "shared memory channels are full (" + std::to_string(channelCap_) +
                         "; raise sharedMemory.channels)";
            }
            return -1;
        }
        ShmChannel* c = slot(int(count));
        copyName(c->name, kNameBytes, name);
        c->bits.store(toBits(0.0), std::memory_order_relaxed);
        c->writes.store(0, std::memory_order_relaxed);
        c->state.store(kReady, std::memory_order_release);
        header()->channelCount.store(count + 1, std::memory_order_release);
        found = int(count);
    }
    unlockCreate();
    return found;
}

double ShmTable::read(int ch) const {
    if (ch < 0 || std::uint32_t(ch) >= channelCap_) return 0.0;
    return fromBits(slot(ch)->bits.load(std::memory_order_acquire));
}

std::uint64_t ShmTable::writes(int ch) const {
    if (ch < 0 || std::uint32_t(ch) >= channelCap_) return 0;
    return slot(ch)->writes.load(std::memory_order_acquire);
}

void ShmTable::write(int ch, double value) {
    if (ch < 0 || std::uint32_t(ch) >= channelCap_) return;
    ShmChannel* c = slot(ch);
    c->bits.store(toBits(value), std::memory_order_release);
    c->writes.fetch_add(1, std::memory_order_acq_rel);
}

std::vector<ChannelInfo> ShmTable::channels() const {
    std::vector<ChannelInfo> out;
    const std::uint32_t count = channelCount();
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        const ShmChannel* c = slot(int(i));
        if (c->state.load(std::memory_order_acquire) != kReady) continue;
        ChannelInfo info;
        info.index = int(i);
        info.name = readName(c->name, kNameBytes);
        info.value = fromBits(c->bits.load(std::memory_order_acquire));
        info.writes = c->writes.load(std::memory_order_acquire);
        out.push_back(std::move(info));
    }
    return out;
}

void ShmTable::publishSnapshot(const ChannelSnapshot& info) {
    if (!owner_) return;
    ShmSnapshot* sn = snapshot();
    double* values = reinterpret_cast<double*>(reinterpret_cast<char*>(sn) + sizeof(ShmSnapshot));
    const std::uint64_t s = sn->seq.load(std::memory_order_relaxed);
    sn->seq.store(s + 1, std::memory_order_relaxed);  // 奇数 = 書いている途中
    std::atomic_thread_fence(std::memory_order_release);

    const std::uint32_t n = channelCount();
    sn->step = info.step;
    sn->simTime = info.simTime;
    sn->generation = info.generation;
    sn->mode = info.mode;
    sn->count = n;
    for (std::uint32_t i = 0; i < n; ++i) {
        values[i] = fromBits(slot(int(i))->bits.load(std::memory_order_acquire));
    }

    sn->seq.store(s + 2, std::memory_order_release);
}

bool ShmTable::readSnapshot(ChannelSnapshot& out, int retries) const {
    const ShmSnapshot* sn = snapshot();
    const double* values =
        reinterpret_cast<const double*>(reinterpret_cast<const char*>(sn) + sizeof(ShmSnapshot));
    ShmSnapshot head;
    for (int attempt = 0; attempt <= retries; ++attempt) {
        const std::uint64_t s1 = sn->seq.load(std::memory_order_acquire);
        if (s1 & 1u) {
            std::this_thread::yield();
            continue;
        }
        std::memcpy(static_cast<void*>(&head), sn, sizeof head);
        const std::uint32_t n = std::min(head.count, channelCap_);
        out.values.resize(n);
        if (n > 0) std::memcpy(out.values.data(), values, n * sizeof(double));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sn->seq.load(std::memory_order_relaxed) != s1) continue;
        out.step = head.step;
        out.simTime = head.simTime;
        out.generation = head.generation;
        out.mode = head.mode;
        return true;
    }
    return false;
}

bool ShmTable::readSnapshot(const std::vector<std::string>& names, ChannelSnapshot& info,
                            std::vector<double>& values, int retries) {
    if (!readSnapshot(info, retries)) return false;
    values.assign(names.size(), std::numeric_limits<double>::quiet_NaN());
    for (std::size_t k = 0; k < names.size(); ++k) {
        const int ch = channel(names[k], false);
        if (ch >= 0 && std::size_t(ch) < info.values.size()) values[k] = info.values[std::size_t(ch)];
    }
    return true;
}

void ShmTable::publishFrame(const FrameInfo& info, const std::vector<BodyRecord>& bodies) {
    if (!owner_) return;
    ShmFrame* f = frame();
    const std::uint64_t s = f->seq.load(std::memory_order_relaxed);
    f->seq.store(s + 1, std::memory_order_relaxed);  // 奇数 = 書いている途中
    std::atomic_thread_fence(std::memory_order_release);

    const std::uint32_t n = std::uint32_t(std::min<std::size_t>(bodies.size(), bodyCap_));
    f->frame = info.frame;
    f->simTime = info.simTime;
    f->generation = info.generation;
    f->mode = info.mode;
    f->bodyCount = n;
    copyName(f->scene, kSceneBytes, info.scene);
    for (std::uint32_t i = 0; i < n; ++i) {
        const BodyRecord& r = bodies[i];
        ShmBody* b = body(i);
        copyName(b->name, kNameBytes, r.name);
        b->index = r.index;
        b->flags = r.flags;
        std::memcpy(b->p, r.p, sizeof b->p);
        std::memcpy(b->q, r.q, sizeof b->q);
        std::memcpy(b->v, r.v, sizeof b->v);
        std::memcpy(b->w, r.w, sizeof b->w);
    }

    f->seq.store(s + 2, std::memory_order_release);
    header()->heartbeat.fetch_add(1, std::memory_order_acq_rel);
}

bool ShmTable::readFrame(FrameInfo& info, std::vector<BodyRecord>* bodies, int retries) const {
    const ShmFrame* f = frame();
    ShmFrame head;
    std::vector<ShmBody> raw;
    for (int attempt = 0; attempt <= retries; ++attempt) {
        const std::uint64_t s1 = f->seq.load(std::memory_order_acquire);
        if (s1 & 1u) {
            std::this_thread::yield();
            continue;
        }
        // 中身はふつうの値として写す（書き手と重なったら下の seq の比較で捨てる）。
        std::memcpy(static_cast<void*>(&head), f, sizeof head);
        const std::uint32_t n = std::min(head.bodyCount, bodyCap_);
        if (bodies) {
            raw.resize(n);
            if (n > 0) std::memcpy(static_cast<void*>(raw.data()), body(0), n * sizeof(ShmBody));
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        if (f->seq.load(std::memory_order_relaxed) != s1) continue;

        info.frame = head.frame;
        info.simTime = head.simTime;
        info.generation = head.generation;
        info.mode = head.mode;
        info.scene = readName(head.scene, kSceneBytes);
        if (bodies) {
            bodies->clear();
            bodies->reserve(n);
            for (const ShmBody& b : raw) {
                BodyRecord r;
                r.name = readName(b.name, kNameBytes);
                r.index = b.index;
                r.flags = b.flags;
                std::memcpy(r.p, b.p, sizeof r.p);
                std::memcpy(r.q, b.q, sizeof r.q);
                std::memcpy(r.v, b.v, sizeof r.v);
                std::memcpy(r.w, b.w, sizeof r.w);
                bodies->push_back(std::move(r));
            }
        }
        return true;
    }
    return false;
}

}  // namespace shm
}  // namespace wizengine
