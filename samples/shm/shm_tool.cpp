// 共有メモリの道具（外のプログラムの見本。エンジンの src/shm/ だけを使う）。
//
//   shm_tool [--name N] list                 … チャンネルの一覧（名前・値・書いた回数）
//   shm_tool [--name N] get <チャンネル>      … 1 つの値
//   shm_tool [--name N] set <チャンネル> <値> … 書く（無ければ作る）
//   shm_tool [--name N] snapshot [CH...]     … 同じステップの組（時刻と全チャンネル / 指定の
//                                               チャンネル）。エンジンが物理のステップごとに写す
//   shm_tool [--name N] bodies               … いまのフレーム（シーン・時刻・物の状態）
//   shm_tool [--name N] watch [秒]           … チャンネルと物を 0.5 秒ごとに表示（既定 10 秒）
//   shm_tool --name N host [秒]              … 試験用: エンジンの代わりに領域を作り、
//                                               フレームを 100 Hz で書き続ける（既定 30 秒）
//
// 名前の既定は "CharonCore"（config.json の sharedMemory.name）。ビルドは同じフォルダの
// CMakeLists.txt（README.md）。
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "shm/ShmTable.h"

namespace shm = wizengine::shm;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: shm_tool [--name NAME] list | get CH | set CH VALUE | snapshot [CH...] | bodies | "
                 "watch [SEC] | host [SEC]\n");
    return 2;
}

std::unique_ptr<shm::ShmTable> openTable(const std::string& name) {
    std::string error;
    auto t = shm::ShmTable::open(name, error);
    if (!t) std::fprintf(stderr, "error: %s\n", error.c_str());
    return t;
}

void printChannels(const shm::ShmTable& t) {
    const auto list = t.channels();
    std::printf("channels: %zu / %u\n", list.size(), t.channelCapacity());
    for (const auto& c : list) {
        std::printf("  [%3d] %-32s % .6g  (writes %llu)\n", c.index, c.name.c_str(), c.value,
                    static_cast<unsigned long long>(c.writes));
    }
}

void printFrame(const shm::ShmTable& t) {
    shm::FrameInfo info;
    std::vector<shm::BodyRecord> bodies;
    if (!t.readFrame(info, &bodies)) {
        std::printf("frame: busy (could not get a consistent copy)\n");
        return;
    }
    std::printf("frame %llu  scene \"%s\"  %s  t = %.3f s  generation %llu  heartbeat %llu  owner %s\n",
                static_cast<unsigned long long>(info.frame), info.scene.c_str(),
                info.mode == shm::kModeSimulate ? "simulate" : "editor", info.simTime,
                static_cast<unsigned long long>(info.generation),
                static_cast<unsigned long long>(t.heartbeat()), t.ownerAlive() ? "alive" : "gone");
    for (const auto& b : bodies) {
        std::printf("  #%-3d %-20s p (% .3f % .3f % .3f)  v (% .3f % .3f % .3f)%s%s\n", b.index,
                    b.name.empty() ? "-" : b.name.c_str(), b.p[0], b.p[1], b.p[2], b.v[0], b.v[1],
                    b.v[2], (b.flags & shm::kBodyFixed) ? "  fixed" : "",
                    (b.flags & shm::kBodyKinematic) ? "  kinematic" : "");
    }
}

int printSnapshot(shm::ShmTable& t, const std::vector<std::string>& names) {
    shm::ChannelSnapshot info;
    if (names.empty()) {
        if (!t.readSnapshot(info)) {
            std::printf("snapshot: busy (could not get a consistent copy)\n");
            return 1;
        }
        std::printf("step %llu  t = %.4f s  %s\n", static_cast<unsigned long long>(info.step),
                    info.simTime, info.mode == shm::kModeSimulate ? "simulate" : "editor");
        for (const auto& c : t.channels()) {
            if (std::size_t(c.index) < info.values.size()) {
                std::printf("  %-32s % .6g\n", c.name.c_str(), info.values[std::size_t(c.index)]);
            }
        }
        return 0;
    }
    std::vector<double> values;
    if (!t.readSnapshot(names, info, values)) {
        std::printf("snapshot: busy (could not get a consistent copy)\n");
        return 1;
    }
    std::printf("step %llu  t = %.4f s", static_cast<unsigned long long>(info.step), info.simTime);
    for (std::size_t k = 0; k < names.size(); ++k) std::printf("  %s=% .6g", names[k].c_str(), values[k]);
    std::printf("\n");
    return 0;
}

// 試験用の持ち主: 物 1 つが円を描き、チャンネル host_time に時刻を書く。
int host(const std::string& name, double seconds) {
    shm::ShmOptions opt;
    opt.name = name;
    opt.channels = 64;
    opt.bodies = 16;
    opt.producer = "shm_tool host";
    std::string error;
    auto t = shm::ShmTable::create(opt, error);
    if (!t) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    std::printf("hosting \"%s\" (%zu bytes) for %.0f s\n", name.c_str(), t->bytes(), seconds);
    const int ch = t->channel("host_time", true);
    const int echoIn = t->channel("echo_in", true);
    const int echoOut = t->channel("echo_out", true);
    const auto start = std::chrono::steady_clock::now();
    std::uint64_t frame = 0;
    for (;;) {
        const double time =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (time > seconds) break;
        t->write(ch, time);
        // echo_in に書かれた値の 2 倍を echo_out へ（外のプログラムとの往復の確かめ）。
        const double in = t->read(echoIn);
        if (t->read(echoOut) != in * 2.0) t->write(echoOut, in * 2.0);
        shm::FrameInfo info;
        info.frame = ++frame;
        info.simTime = time;
        info.mode = shm::kModeSimulate;
        info.scene = "shm_tool_host";
        shm::BodyRecord b;
        b.name = "orbiter";
        b.index = 0;
        b.p[0] = std::cos(time);
        b.p[1] = 1.0;
        b.p[2] = std::sin(time);
        b.v[0] = -std::sin(time);
        b.v[2] = std::cos(time);
        t->publishFrame(info, {b});
        shm::ChannelSnapshot snap;
        snap.step = frame;
        snap.simTime = time;
        snap.mode = shm::kModeSimulate;
        t->publishSnapshot(snap);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string name = "CharonCore";
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--name" && i + 1 < argc) {
            name = argv[++i];
        } else {
            args.push_back(a);
        }
    }
    if (args.empty()) return usage();
    const std::string& cmd = args[0];

    if (cmd == "host") return host(name, args.size() > 1 ? std::atof(args[1].c_str()) : 30.0);

    auto t = openTable(name);
    if (!t) return 1;
    if (cmd == "list") {
        printChannels(*t);
    } else if (cmd == "get" && args.size() == 2) {
        std::string error;
        const int ch = t->channel(args[1], false, &error);
        if (ch < 0) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        std::printf("%.17g\n", t->read(ch));
    } else if (cmd == "set" && args.size() == 3) {
        std::string error;
        const int ch = t->channel(args[1], true, &error);
        if (ch < 0) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        t->write(ch, std::atof(args[2].c_str()));
    } else if (cmd == "snapshot") {
        return printSnapshot(*t, std::vector<std::string>(args.begin() + 1, args.end()));
    } else if (cmd == "bodies") {
        printFrame(*t);
    } else if (cmd == "watch") {
        const double seconds = args.size() > 1 ? std::atof(args[1].c_str()) : 10.0;
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() <
               seconds) {
            if (t->stale()) {
                std::printf("-- the engine closed or recreated the table; reopening\n");
                t = openTable(name);
                if (!t) return 1;
            }
            printChannels(*t);
            printFrame(*t);
            std::printf("\n");
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    } else {
        return usage();
    }
    return 0;
}
