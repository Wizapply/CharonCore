// 頭の無いバッチ実行（BatchRun.h の冒頭が全体）。
#include "app/BatchRun.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/AppConfig.h"
#include "app/EngineComponents.h"
#include "components/ControlComponent.h"
#include "core/Log.h"
#include "document/EditorTypes.h"
#include "physics/PhysicsTuning.h"
#include "physics/PhysicsWorld.h"
#include "physics/PluginWorld.h"
#include "render/Renderer.h"
#include "scene/EditorState.h"
#include "scene/Scene.h"

namespace {

namespace fs = std::filesystem;
namespace ed = wizengine::editor;

struct Sweep {
    std::string name;
    std::vector<double> values;
};

struct Options {
    std::string scene;
    double until = 10.0;
    std::string out;
    std::vector<std::pair<std::string, double>> sets;
    std::vector<Sweep> sweeps;
    std::set<std::string> formulas;  // 空 = 全部の制御器
    int every = 1;
};

void usage() {
    std::printf(
        "usage: CharonCore batch <scene> [--until seconds] [--out folder]\n"
        "                        [--set name=value]... [--sweep name=start:end:count | name=v1,v2,...]...\n"
        "                        [--formula name]... [--every N]\n"
        "  Runs the scene headless (no rendering, no streaming) as fast as possible and writes the\n"
        "  controllers' recordings as CSV: <out>/run_NNNN/<formula>.csv and <out>/summary.csv.\n"
        "  --set / --sweep change control-panel parameters (<control><param>) for every run;\n"
        "  several --sweep options run every combination.\n");
}

bool parseNumber(const std::string& s, double& v) {
    if (s.empty()) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end && *end == '\0' && std::isfinite(v);
}

// "name=a:b:n"（始めから終わりまで n 個、両端を含む）か "name=v1,v2,..."。
bool parseSweep(const std::string& arg, Sweep& sw, std::string& error) {
    const std::size_t eq = arg.find('=');
    if (eq == std::string::npos || eq == 0) {
        error = "--sweep needs name=start:end:count or name=v1,v2,... (got \"" + arg + "\")";
        return false;
    }
    sw.name = arg.substr(0, eq);
    const std::string rest = arg.substr(eq + 1);
    if (rest.find(':') != std::string::npos) {
        std::vector<std::string> parts;
        std::size_t b = 0;
        for (;;) {
            const std::size_t c = rest.find(':', b);
            parts.push_back(rest.substr(b, c == std::string::npos ? std::string::npos : c - b));
            if (c == std::string::npos) break;
            b = c + 1;
        }
        double a = 0, z = 0, n = 0;
        if (parts.size() != 3 || !parseNumber(parts[0], a) || !parseNumber(parts[1], z) ||
            !parseNumber(parts[2], n) || n < 1 || n > 10000 || n != std::floor(n)) {
            error = "--sweep " + arg + ": needs start:end:count (count = 1..10000)";
            return false;
        }
        for (int i = 0; i < int(n); ++i) {
            sw.values.push_back(n == 1 ? a : a + (z - a) * double(i) / (n - 1.0));
        }
        return true;
    }
    std::size_t b = 0;
    for (;;) {
        const std::size_t c = rest.find(',', b);
        const std::string item = rest.substr(b, c == std::string::npos ? std::string::npos : c - b);
        double v = 0;
        if (!parseNumber(item, v)) {
            error = "--sweep " + arg + ": \"" + item + "\" is not a number";
            return false;
        }
        sw.values.push_back(v);
        if (c == std::string::npos) break;
        b = c + 1;
    }
    return !sw.values.empty();
}

bool parseArgs(int argc, char** argv, Options& o, std::string& error) {
    bool seenBatch = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&](const char* what, std::string& v) {
            if (i + 1 >= argc) {
                error = std::string(what) + " needs a value";
                return false;
            }
            v = argv[++i];
            return true;
        };
        std::string v;
        if (a == "--config" || a == "--physics-cores" || a == "--render-cores" ||
            a == "--physics-threads") {  // main が読む（値も飛ばす）
            ++i;
        } else if (a == "--until") {
            double t = 0;
            if (!value("--until", v)) return false;
            if (!parseNumber(v, t) || t <= 0 || t > 1e7) {
                error = "--until needs a positive number of seconds";
                return false;
            }
            o.until = t;
        } else if (a == "--out") {
            if (!value("--out", o.out)) return false;
        } else if (a == "--set") {
            if (!value("--set", v)) return false;
            const std::size_t eq = v.find('=');
            double x = 0;
            if (eq == std::string::npos || eq == 0 || !parseNumber(v.substr(eq + 1), x)) {
                error = "--set needs name=value (got \"" + v + "\")";
                return false;
            }
            o.sets.emplace_back(v.substr(0, eq), x);
        } else if (a == "--sweep") {
            if (!value("--sweep", v)) return false;
            Sweep sw;
            if (!parseSweep(v, sw, error)) return false;
            o.sweeps.push_back(std::move(sw));
        } else if (a == "--formula") {
            if (!value("--formula", v)) return false;
            o.formulas.insert(v);
        } else if (a == "--every") {
            double n = 0;
            if (!value("--every", v)) return false;
            if (!parseNumber(v, n) || n < 1 || n > 1e6) {
                error = "--every needs a whole number >= 1";
                return false;
            }
            o.every = int(n);
        } else if (a == "--scene") {
            if (!value("--scene", o.scene)) return false;
        } else if (a == "--help" || a == "-h") {
            error = "help";
            return false;
        } else if (a.rfind("--", 0) == 0) {
            error = "unknown option " + a;
            return false;
        } else if (!seenBatch && a == "batch") {
            seenBatch = true;
        } else if (o.scene.empty()) {
            o.scene = a;
        } else {
            error = "unexpected argument \"" + a + "\"";
            return false;
        }
    }
    // 拡張子・パスを書いても名前だけ（main の --scene と同じ）。
    const std::size_t slash = o.scene.find_last_of("/\\");
    if (slash != std::string::npos) o.scene = o.scene.substr(slash + 1);
    if (o.scene.size() > 4 && o.scene.compare(o.scene.size() - 4, 4, ".xml") == 0) {
        o.scene.resize(o.scene.size() - 4);
    }
    if (o.scene.empty()) {
        error = "the scene name is missing";
        return false;
    }
    if (o.out.empty()) o.out = "batch/" + o.scene;
    return true;
}

std::string fmtValue(double v) {
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%.9g", v);
    return buf;
}

// CSV の 1 欄（, " 改行を含めば " で囲む）。
std::string csvField(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    std::string q = "\"";
    for (char c : s) q += c == '"' ? std::string("\"\"") : std::string(1, c);
    return q + "\"";
}

}  // namespace

int runBatch(int argc, char** argv, wizengine::AppConfig& cfg, const std::string& materialPath) {
    Options opt;
    std::string error;
    if (!parseArgs(argc, argv, opt, error)) {
        if (error != "help") std::fprintf(stderr, "batch: %s\n", error.c_str());
        usage();
        return error == "help" ? 0 : 2;
    }

    // ---- エンジン（描かない）------------------------------------------------------
    wizengine::physics::setPhysicsPluginPath(cfg.scene.physicsPlugin);
    PhysicsWorld physics(cfg.scene.backend);
    wizengine::Renderer renderer(64, 64, materialPath);
    SceneSystemConfig sys = cfg.scene;
    sys.startupScene = opt.scene;
    sys.startMode = ed::AppMode::Simulate;
    sys.editorEnabled = false;
    sys.idleWhenUnwatched = false;
    Scene scene(physics, renderer, sys);
    if (cfg.cpu.physicsThreads >= 1) physics.setNumThreads(cfg.cpu.physicsThreads);
    scene.build();
    if (scene.editor().sceneFile() != opt.scene) {
        std::fprintf(stderr, "batch: scene \"%s\" could not be loaded (see the log above)\n",
                     opt.scene.c_str());
        return 2;
    }
    PhysicsTuning tuning;
    tuning.substeps.store(scene.substeps());
    tuning.physicsHz.store(scene.physicsHz());
    const EngineComponents engine = addEngineComponents(scene, tuning, nullptr);
    ControlComponent* control = engine.control;
    scene.applyPendingEdits();
    if (scene.mode() != ed::AppMode::Simulate) {
        std::fprintf(stderr, "batch: the scene did not start in simulate mode\n");
        return 2;
    }

    // ---- パラメータ ------------------------------------------------------------------
    std::map<std::string, ed::ParamDesc> params;
    for (const auto& p : scene.editor().params()) params[p.name] = p;
    {
        std::vector<std::string> unknown;
        for (const auto& s : opt.sets) {
            if (!params.count(s.first)) unknown.push_back(s.first);
        }
        for (const auto& s : opt.sweeps) {
            if (!params.count(s.name)) unknown.push_back(s.name);
        }
        if (!unknown.empty()) {
            std::string have;
            for (const auto& kv : params) have += (have.empty() ? "" : ", ") + kv.first;
            for (const auto& u : unknown) {
                std::fprintf(stderr, "batch: the scene has no parameter \"%s\"\n", u.c_str());
            }
            std::fprintf(stderr, "batch: parameters of %s: %s\n", opt.scene.c_str(),
                         have.empty() ? "(none)" : have.c_str());
            return 2;
        }
    }
    // 走行 = 掃引の全部の組み合わせ（掃引が無ければ 1 回）。
    std::size_t runs = 1;
    for (const auto& s : opt.sweeps) {
        runs *= s.values.size();
        if (runs > 10000) {
            std::fprintf(stderr, "batch: more than 10000 runs - make the sweeps smaller\n");
            return 2;
        }
    }

    // ---- 書く場所 --------------------------------------------------------------------
    std::error_code ec;
    fs::create_directories(opt.out, ec);
    if (ec) {
        std::fprintf(stderr, "batch: cannot create %s: %s\n", opt.out.c_str(), ec.message().c_str());
        return 2;
    }
    std::ofstream summary(fs::path(opt.out) / "summary.csv", std::ios::binary);
    if (!summary) {
        std::fprintf(stderr, "batch: cannot write %s/summary.csv\n", opt.out.c_str());
        return 2;
    }
    // 結果の一覧に出すパラメータ（掃引と --set の名前、重ならずに書いた順）。
    std::vector<std::string> paramCols;
    for (const auto& s : opt.sweeps) paramCols.push_back(s.name);
    for (const auto& s : opt.sets) {
        if (std::find(paramCols.begin(), paramCols.end(), s.first) == paramCols.end()) {
            paramCols.push_back(s.first);
        }
    }
    std::vector<std::string> scopeCols;  // "計算式/scope:名前"（最初の走行の後に決まる）
    bool headerWritten = false;

    LOGI("batch", "scene %s: %zu run(s) to t = %.3f s, output %s", opt.scene.c_str(), runs,
         opt.until, fs::absolute(opt.out).string().c_str());
    int exitCode = 0;
    const auto batchStart = std::chrono::steady_clock::now();
    for (std::size_t run = 0; run < runs; ++run) {
        // このパスの値: --set、その上に掃引の組み合わせ（後ろの掃引ほど速く回る）。
        std::map<std::string, double> values;
        for (const auto& s : opt.sets) values[s.first] = s.second;
        {
            std::size_t k = run;
            for (std::size_t i = opt.sweeps.size(); i-- > 0;) {
                const auto& sw = opt.sweeps[i];
                values[sw.name] = sw.values[k % sw.values.size()];
                k /= sw.values.size();
            }
        }
        if (!values.empty()) scene.editor().setParamValues(values);
        scene.applyPendingEdits();
        scene.reset();  // 制御器・記録・物の姿勢を最初から（世代が進む）
        std::uint64_t since = 0;
        control->rowsSince(since);  // 前の走行の残りは読み捨てる

        char dirName[32];
        std::snprintf(dirName, sizeof(dirName), "run_%04zu", run + 1);
        const fs::path dir = fs::path(opt.out) / dirName;
        fs::create_directories(dir, ec);
        struct Writer {
            std::ofstream file;
            long counter = 0;
            std::vector<std::string> names;
            std::vector<double> last;
        };
        std::map<std::string, Writer> writers;
        auto flush = [&]() {
            for (auto& chunk : control->rowsSince(since)) {
                if (!opt.formulas.empty() && !opt.formulas.count(chunk.formula)) continue;
                Writer& w = writers[chunk.formula];
                if (!w.file.is_open()) {
                    w.file.open(dir / (chunk.formula + ".csv"), std::ios::binary);
                    w.names = chunk.names;
                    std::string h = "time";
                    for (const auto& n : chunk.names) h += "," + csvField(n);
                    w.file << h << "\n";
                }
                for (const auto& row : chunk.rows) {
                    w.last = row;
                    if (w.counter++ % opt.every != 0) continue;
                    std::string line;
                    for (std::size_t i = 0; i < row.size(); ++i) {
                        if (i) line += ',';
                        line += fmtValue(row[i]);
                    }
                    w.file << line << "\n";
                }
            }
        };

        const auto t0 = std::chrono::steady_clock::now();
        auto lastLog = t0;
        double simT = 0.0;
        long steps = 0;
        std::string status = "ok";
        while (true) {
            const int hz = scene.physicsHz() < 1 ? 1 : scene.physicsHz();
            const int substeps = scene.substeps() < 1 ? 1 : scene.substeps();
            const double stepDt = 1.0 / hz;
            if (simT + stepDt * 0.5 > opt.until) break;
            scene.applyPendingEdits();
            if (scene.takeResetRequest()) {
                status = "scene:reset";
                break;
            }
            bool stop = false;
            for (const auto& posted : scene.takePostedCommands()) {
                const auto& msg = posted.second;
                const std::string cmd = msg.value("cmd", "");
                // paused の無い pause は切り替え（イベントの appControl）= 走っているので止める。
                if (cmd == "pause" && (!msg.contains("paused") ||
                                       (msg["paused"].is_boolean() && msg["paused"].get<bool>()))) {
                    status = control->assertFailures() > 0 ? "assert" : "paused";
                    stop = true;
                } else if (cmd == "mode") {
                    status = "stopped";
                    stop = true;
                }
            }
            if (stop) break;
            try {
                for (int i = 0; i < substeps; ++i) scene.stepPhysics(stepDt / substeps);
                scene.endPhysicsPass();
            } catch (const std::exception& e) {
                status = std::string("exception: ") + e.what();
                exitCode = 1;
                break;
            } catch (...) {
                status = "exception";
                exitCode = 1;
                break;
            }
            simT += stepDt;
            ++steps;
            if (steps % 2000 == 0) flush();
            const auto now = std::chrono::steady_clock::now();
            if (now - lastLog > std::chrono::seconds(2)) {
                lastLog = now;
                const double wall = std::chrono::duration<double>(now - t0).count();
                LOGI("batch", "run %zu/%zu: t = %.2f / %.2f s (%.1fx real time)", run + 1, runs, simT,
                     opt.until, simT / (wall > 1e-6 ? wall : 1e-6));
            }
        }
        flush();
        const double wall =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

        // ---- 結果の一覧 ----
        if (!headerWritten) {
            for (const auto& kv : writers) {
                for (const auto& n : kv.second.names) {
                    if (n.rfind("scope:", 0) == 0) scopeCols.push_back(kv.first + "/" + n);
                }
            }
            std::string h = "run";
            for (const auto& c : paramCols) h += "," + csvField(c);
            h += ",t_end,steps,wall_s,status,assert_failures";
            for (const auto& c : scopeCols) h += "," + csvField(c);
            summary << h << "\n";
            headerWritten = true;
        }
        // 実際に使ったパラメータの値（範囲・刻み・選択肢に丸められた後）。
        std::map<std::string, double> used;
        for (const auto& p : scene.editor().params()) used[p.name] = p.value;
        std::string line = std::to_string(run + 1);
        for (const auto& c : paramCols) line += "," + fmtValue(used[c]);
        line += "," + fmtValue(simT) + "," + std::to_string(steps) + "," + fmtValue(wall) + "," +
                csvField(status) + "," + std::to_string(control->assertFailures());
        for (const auto& c : scopeCols) {
            const std::size_t slash = c.find('/');
            const auto w = writers.find(c.substr(0, slash));
            std::string cell;
            if (w != writers.end() && !w->second.last.empty()) {
                const auto& names = w->second.names;
                const auto it = std::find(names.begin(), names.end(), c.substr(slash + 1));
                const std::size_t col = std::size_t(it - names.begin()) + 1;  // 0 = time
                if (it != names.end() && col < w->second.last.size()) cell = fmtValue(w->second.last[col]);
            }
            line += "," + cell;
        }
        summary << line << "\n";
        summary.flush();
        std::string desc;
        for (const auto& c : paramCols) desc += " " + c + "=" + fmtValue(used[c]);
        LOGI("batch", "run %zu/%zu%s: t = %.3f s, %ld steps, %.2f s (%.1fx real time), %s", run + 1,
             runs, desc.c_str(), simT, steps, wall, simT / (wall > 1e-6 ? wall : 1e-6), status.c_str());
    }
    const double total =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - batchStart).count();
    LOGI("batch", "done: %zu run(s) in %.2f s - %s", runs, total,
         fs::absolute(fs::path(opt.out) / "summary.csv").string().c_str());
    return exitCode;
}
