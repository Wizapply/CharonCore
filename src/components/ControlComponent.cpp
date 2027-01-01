#include "components/ControlComponent.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <system_error>
#include <utility>

#include "components/VehicleComponent.h"
#include "components/EffectsComponent.h"
#include "core/AssetError.h"
#include "core/FileBytes.h"
#include "core/Log.h"
#include "core/MathConstants.h"
#include "formula/FormulaText.h"
#include "scene/Scene.h"
#include "ui/UiProps.h"
#include "ui/UiTypes.h"
#include "shm/ShmTable.h"

namespace ctl = wizengine::control;
namespace ed = wizengine::editor;
namespace veh = wizengine::vehicle;
namespace fml = wizengine::formula;

namespace {

// 記録の上限（制御器ごと）。240 Hz で約 3.5 分。
constexpr std::size_t kMaxRows = 50000;
// 記録 1 本が持つ値の数の上限（約 40 MB）。出力が数千〜数万ある制御器で毎刻みの行が
// 溜まり続けてメモリを食い尽くさないよう、行の数をこの値 / 行の幅に下げる（最低 200 行）。
constexpr std::size_t kMaxSeriesValues = 5000000;
constexpr std::size_t kMinRows = 200;
// 状態の公開（0.2 秒ごと）で 1 つの制御器から出す出力の名前と値の数の上限。超えた分は
// 数（outputCount）だけ出す（数十万の名前を毎回 JSON にすると物理の刻みより重くなる）。
constexpr std::size_t kStatusMaxOutputs = 2000;

ctl::Vec3 toVec(const chrono::ChVector3d& v) { return ctl::Vec3{v.x(), v.y(), v.z()}; }
chrono::ChVector3d toChrono(const ctl::Vec3& v) { return chrono::ChVector3d(v.x, v.y, v.z); }

// 番号 → 値の小さな表（番号の昇順に並べた vector）から引く。無ければ既定値の要素を足す
// = std::map の operator[] と同じ。先頭から歩けば番号の昇順（std::map と同じ並び）。
// 返した参照は、同じ表へ次に足すまで有効。
template <class T>
T& slotFor(std::vector<std::pair<int, T>>& table, int key) {
    auto it = std::lower_bound(table.begin(), table.end(), key,
                               [](const std::pair<int, T>& e, int k) { return e.first < k; });
    if (it == table.end() || it->first != key) it = table.insert(it, std::make_pair(key, T{}));
    return it->second;
}

const char* sourceName(ctl::Source s) {
    switch (s) {
        case ctl::Source::Time: return "time";
        case ctl::Source::Body: return "body";
        case ctl::Source::Joint: return "joint";
        case ctl::Source::Vehicle: return "vehicle";
        case ctl::Source::Shaft: return "shaft";
        case ctl::Source::Scope: return "scope";
        case ctl::Source::Param: return "param";
        case ctl::Source::Emitter: return "emitter";
        case ctl::Source::Var: return "var";
        case ctl::Source::Transmission: return "trans";
        case ctl::Source::Air: return "air";
        case ctl::Source::Gravity: return "gravity";
        case ctl::Source::Ray: return "ray";
        case ctl::Source::Contact: return "contact";
        case ctl::Source::Audio: return "audio";
        case ctl::Source::Table: return "table";
        case ctl::Source::Shm: return "shm";
        case ctl::Source::Key: return "key";
        case ctl::Source::Drive: return "drive";
        case ctl::Source::Scene: return "scene";
        case ctl::Source::Ui: return "ui";
        case ctl::Source::View: return "view";
        case ctl::Source::Hand: return "hand";
    }
    return "?";
}

// air:<量> の名前 → 上書きの項目（書ける量。ControlSignals の airActuatorNames と同じ）。
bool airField(const std::string& q, wizengine::fluid::AirOverride::Field& out) {
    using F = wizengine::fluid::AirOverride;
    static const std::pair<const char*, F::Field> table[] = {
        {"density", F::Density},   {"temperature", F::Temperature}, {"humidity", F::Humidity},
        {"pressure", F::Pressure}, {"altitude", F::Altitude},       {"wind_x", F::WindX},
        {"wind_y", F::WindY},      {"wind_z", F::WindZ},            {"drag", F::Drag},
        {"lift", F::Lift},         {"magnus", F::Magnus},
    };
    for (const auto& e : table) {
        if (q == e.first) {
            out = e.second;
            return true;
        }
    }
    return false;
}

// gravity:<量> → 配列の番号（cx cy cz strength）。知らない名前は -1。
int gravityIndex(const std::string& q) {
    if (q == "cx") return 0;
    if (q == "cy") return 1;
    if (q == "cz") return 2;
    if (q == "strength") return 3;
    return -1;
}

// air:<量> の今の値（ControlSignals の airSensorNames と同じ名前）。
double airQuantity(const wizengine::fluid::AirState& a, const std::string& q) {
    if (q == "density") return a.density;
    if (q == "temperature") return a.temperature;
    if (q == "humidity") return a.humidity;
    if (q == "pressure") return a.pressure;
    if (q == "local_pressure") return a.localPressure;
    if (q == "altitude") return a.altitude;
    if (q == "wind_x") return a.wind.x;
    if (q == "wind_y") return a.wind.y;
    if (q == "wind_z") return a.wind.z;
    if (q == "drag") return a.drag;
    if (q == "lift") return a.lift;
    if (q == "magnus") return a.magnus;
    return 0.0;
}

}  // namespace

ControlComponent::ControlComponent(VehicleComponent* vehicles) : vehicles_(vehicles) {
    if (fml::LuaRuntime::available()) {
        lua_ = std::make_unique<fml::LuaRuntime>();
        if (lua_->ok()) {
            LOGI("control", "node formulas: %s (jit %s)", lua_->version().c_str(),
                 lua_->jitEnabled() ? "on" : "OFF - formulas will run slowly");
        } else {
            LOGW("control", "node formulas: LuaJIT state could not be created - "
                            "using the C++ interpreter");
            lua_.reset();
        }
    } else {
        LOGI("control", "node formulas: built without LuaJIT - using the C++ interpreter");
    }
}

ControlComponent::~ControlComponent() = default;

// 関数ファイル（標準ライブラリ・use）が変わったら、テキストで書いた計算式を起こし直す。
// 起こし直した計算が前と違う式だけ差し替える（formulaSignature で比べる = 変わらない式の
// 制御器は作り直さない = PID の積分などの状態が続く）。起こせない式は前のグラフのまま。
void ControlComponent::watchFormulaFiles(Scene& scene) {
    const auto now = std::chrono::steady_clock::now();
    if (now - lastLibCheck_ < std::chrono::seconds(1)) return;
    lastLibCheck_ = now;
    const std::uint64_t stamp = fml::formulaFilesStamp();
    if (libStamp_ == 0 || stamp == libStamp_) {
        libStamp_ = stamp;
        return;
    }
    libStamp_ = stamp;
    int rebuilt = 0;
    std::vector<std::string> failed;
    for (const auto& g : scene.editor().formulaAssets()) {
        if (g.source.empty()) continue;
        fml::FormulaGraphDesc fresh;
        std::string err;
        std::vector<std::string> warns;
        if (!fml::formulaFromText(g.source, g.name, fresh, err, &warns)) {
            failed.push_back(g.name);
            LOGW("control", "formula '%s' cannot be rebuilt after a library file changed: %s",
                 g.name.c_str(), err.c_str());
            continue;
        }
        if (fml::formulaSignature(fresh) == fml::formulaSignature(g)) continue;
        fresh.name = g.name;
        fresh.source = g.source;
        fresh.file = g.file;
        if (scene.editor().replaceFormulaAsset(std::move(fresh))) ++rebuilt;
    }
    const std::string libError = fml::formulaLibraryStatus();
    if (!libError.empty()) LOGW("control", "%s", libError.c_str());
    LOGI("control", "formula library files changed: %d formula(s) rebuilt, %d failed", rebuilt,
         int(failed.size()));
    std::string msg = "関数ファイルが変わったので式を起こし直しました（" + std::to_string(rebuilt) + " 本";
    if (!failed.empty()) msg += "、起こせない式 " + std::to_string(failed.size()) + " 本は前のまま";
    msg += "）";
    if (!libError.empty()) msg += " 標準ライブラリに問題: 前に読めた中身で続けています（詳細はログ）";
    scene.editor().setStatus(msg);
}

void ControlComponent::onEditorStep(Scene& scene, double dt) {
    (void)dt;
    watchFormulaFiles(scene);
    // 表はエディタ中も読んでおく（列名を /scene の control.tables に出す = 信号名の候補）。
    const std::uint64_t tbv = scene.editor().tableVersion();
    const bool tablesChanged = tbv != tableVersion_;
    if (tablesChanged) {
        tableVersion_ = tbv;
        syncTables(scene);
    }
    if (runtimes_.empty() && joints_.empty() && trans_.empty()) {
        if (tablesChanged) publishStatus();
        return;
    }
    runtimes_.clear();
    joints_.clear();
    // AT の Chrono のシャフト網は止めたら外す（次のシミュレート開始で作り直す）。
    if (!trans_.empty()) scene.physics().removeAllShaftNetworks();
    trans_.clear();
    transVersion_ = ~std::uint64_t(0);
    vars_.clear();
    ++varsEpoch_;  // 結び付きが覚えている置き場（Binding::slot）を無効にする
    asserts_.clear();
    keys_.clear();
    uiClicks_.clear();
    rays_.clear();
    views_.clear();
    time_ = 0.0;
    // 次のシミュレート開始で必ず作り直す。
    generation_ = ~std::uint64_t(0);
    controlVersion_ = ~std::uint64_t(0);
    formulaVersion_ = ~std::uint64_t(0);
    publishStatus();
}

void ControlComponent::onPhysicsStep(Scene& scene, double dt) {
    watchFormulaFiles(scene);
    const std::uint64_t gen = scene.runGeneration();
    const bool fresh = gen != generation_;
    if (fresh) {
        // シミュレートの開始・Reset: 状態（積分・遅延・ジョイントの基準）を捨て、
        // 記録も新しい世代にする。
        generation_ = gen;
        runtimes_.clear();
        joints_.clear();
        trans_.clear();
        transVersion_ = ~std::uint64_t(0);
        vars_.clear();
        ++varsEpoch_;  // 結び付きが覚えている置き場（Binding::slot）を無効にする
        asserts_.clear();
        keys_.clear();
        uiClicks_.clear();
        scene.takeUiClicks();  // 前の走行で押したぶんは数えない
        rays_.clear();
        views_.clear();
        time_ = 0.0;
        controlVersion_ = ~std::uint64_t(0);
        // 表: 再生時刻は「書いていない」に戻し、ファイルが替わっていれば読み直す。
        for (auto& t : tables_) {
            t.playTime = 0.0;
            t.written = false;
        }
        tableVersion_ = ~std::uint64_t(0);
        std::lock_guard<std::mutex> lk(mutex_);
        series_.clear();
        ++run_;
        jumps_ = scene.editor().jumps();
        jumpDone_.assign(jumps_.size(), 0);
    }
    applyJumps(scene);
    // 押されたキー（key:<名前> の回数）。制御器が無くても取り出す（溜めない）。
    for (const auto& k : scene.takeKeyPresses(heldKeys_)) keys_[k] += 1.0;
    // 押された UI のボタン（前のステップでイベントが取り出したもの）。
    for (const auto& c : scene.takeUiClicks()) uiClicks_[c] += 1.0;
    // 表（CSV）。一覧かファイルが変わったら、制御器の結び付き（表と列の番号）を引き直す。
    const std::uint64_t tbv = scene.editor().tableVersion();
    if (tbv != tableVersion_) {
        tableVersion_ = tbv;
        if (syncTables(scene)) rebindTables(scene);
        // 走行の始めに読んだぶんは「替わった」に数えない（key: の回数と同じく 0 から）。
        if (fresh) {
            for (auto& t : tables_) t.changes = 0;
        }
    }
    // パラメータの値（スライダー）。変わったときだけ写す = 毎ステップ
    // EditorState のロックを取らない。式は作り直さない。
    const std::uint64_t pv = scene.editor().paramVersion();
    if (pv != paramVersion_) {
        paramVersion_ = pv;
        params_.clear();
        ++paramsEpoch_;  // 結び付きが覚えている置き場（Binding::slot）を無効にする
        for (const auto& p : scene.editor().params()) params_[p.name] = p.value;
    }
    // AT: 設計値が変わったら作り直す。制御器の結び付き（AT の番号）も変わるので、
    // 制御器もコンパイルし直す（PID の状態は捨てる。AT の定義を変えたのだから妥当）。
    // 物理の系の作り直し・つないだ剛体の作り直しでも網は消えるので作り直す。
    const std::uint64_t tv = scene.editor().transmissionVersion();
    if (tv != transVersion_ || transmissionsStale(scene)) {
        transVersion_ = tv;
        rebuildTransmissions(scene);
        runtimes_.clear();
        controlVersion_ = ~std::uint64_t(0);
    }
    // 直前の積分の結果を読む（センサ trans:<名前>.<量> はこの値 = 前のステップの結果）。
    for (auto& t : trans_) {
        if (t.running) t.driveline->read(scene.physics(), dt);
    }
    const std::uint64_t cv = scene.editor().controlVersion();
    const std::uint64_t fv = scene.editor().formulaVersion();
    const std::uint64_t ev = scene.editor().emitterVersion();
    const std::uint64_t av = scene.editor().audioVersion();
    if (cv != controlVersion_ || fv != formulaVersion_ || ev != emitterVersion_ ||
        av != audioVersion_) {
        controlVersion_ = cv;
        formulaVersion_ = fv;
        emitterVersion_ = ev;
        audioVersion_ = av;
        rebuild(scene);
    }
    if (runtimes_.empty()) {
        // 書く制御器が無い = 音源の音量・高さは文書の値（前に書いていた分を消す）。
        audioWrites_.clear();
        if (!audioOverridden_.empty()) flushAudioWrites(scene);
        // 書く制御器が無い = 空気は文書の値（前に書いていた分を消す）。
        if (airSent_) {
            airWrites_ = wizengine::fluid::AirOverride{};
            scene.setAirOverride(airWrites_);
            airSent_ = false;
        }
        // 重力場も同じ（書いていた分を文書の値へ戻す）。
        if (gravitySent_) {
            clearGravityWrites();
            scene.setGravityOverride(gravityWrites_);
            gravitySent_ = false;
        }
        applyTransmissions(scene, dt);
        time_ += dt;
        return;
    }

    // ジョイントの基準: この世代で最初のステップ（= 置いた姿勢）で全部取る。
    // 途中で制御器を作り直しても、角度は開始時からのまま続く。
    if (joints_.empty()) {
        const auto joints = scene.editor().joints();
        jointEnds_.assign(joints.size(), std::make_pair(-1, -1));
        for (std::size_t j = 0; j < joints.size(); ++j) {
            jointEnds_[j] = std::make_pair(joints[j].bodyA, joints[j].bodyB);
            ctl::JointMeasure m;
            const ed::Vec3d& ax = joints[j].axis;
            m.begin(bodyState(scene, joints[j].bodyA), bodyState(scene, joints[j].bodyB),
                    ctl::Vec3{ax.x, ax.y, ax.z});
            joints_[int(j)] = m;
        }
    }
    jointResults_.clear();
    jointStatsFetched_ = false;
    for (auto& kv : rays_) kv.second.cast = false;  // 前のステップの後に物が動いた
    for (auto& kv : views_) kv.second.read = false;
    viewerSlot_ = -1;
    handsRead_ = false;
    airFetched_ = false;
    contactPairsFetched_ = false;
    airWrites_ = wizengine::fluid::AirOverride{};
    clearGravityWrites();
    // 表の再生時刻: 前のステップにどの制御器も書かなかった表はシミュレートの時間。
    for (auto& t : tables_) {
        if (!t.written) t.playTime = time_;
        t.written = false;
    }

    // ノードの値を見たい計算式（ブラウザのノードエディタが /control/values で頼んでいるもの）。
    std::set<std::string> wanted;
    {
        std::lock_guard<std::mutex> lk(mutex_);
        const auto now = std::chrono::steady_clock::now();
        for (auto it = probeWanted_.begin(); it != probeWanted_.end();) {
            if (now - it->second > std::chrono::seconds(3)) {
                probeValues_.erase(it->first);
                it = probeWanted_.erase(it);
            } else {
                wanted.insert(it->first);
                ++it;
            }
        }
    }

    bool executed = false;
    for (std::size_t r = 0; r < runtimes_.size(); ++r) {
        Runtime& rt = runtimes_[r];
        if (!rt.desc.enabled || !rt.instance) continue;
        // 値を見せる間はインタプリタで回す（LuaJIT の局所変数は読めない）。状態を写すので計算は
        // そのまま続き、結果も同じ（両方の実行系はビット単位で一致する）。見るのをやめたら戻す。
        const bool want = !wanted.empty() && wanted.count(rt.desc.formula) > 0;
        if (want && !rt.instance->slotData()) {
            swapInstance(rt, rt.program->interpret());
            rt.probing = true;
        } else if (!want && rt.probing) {
            std::unique_ptr<fml::FormulaInstance> back;
            std::string err;
            if (lua_) back = lua_->instantiate(rt.program, err);
            if (back) swapInstance(rt, std::move(back));
            rt.probing = false;
        }
        rt.sinceRun += dt;
        const double period = rt.desc.period;
        const bool due = !rt.ran || period <= 0.0 || rt.sinceRun >= period - 1e-9;
        if (due) {
            // 評価の dt は前回の評価からの実際の経過（周期が物理の dt の倍数で
            // なくても積分が合う）。最初の 1 回は名目の周期。
            const double execDt = rt.ran ? rt.sinceRun : (period > 0.0 ? period : dt);
            // 同じ物の姿勢・速度は、この制御器のセンサを読む間に 1 回だけ物理から取る
            // （sensorBodyState）。この間は誰も物理を書かないので、量ごとに取り直した
            // ときと同じ値。出力を当てる（applyOutputs が力・速度を書く）前に必ず捨てる。
            sensorBodies_.clear();
            for (std::size_t i = 0; i < rt.ins.size(); ++i) {
                rt.inVals[i] = rt.ins[i].ok ? readSensor(scene, rt.ins[i]) : 0.0;
            }
            sensorBodies_.clear();
            std::vector<double>& out = rt.outScratch;
            out.assign(rt.outVals.size(), 0.0);
            if (rt.instance->eval(rt.inVals.data(), out.data(), execDt)) {
                rt.outVals.swap(out);
            } else {
                // NaN・実行時エラー: 出力は前回のまま（暴れた値を Chrono へ渡さない）。
                if (rt.failures++ == 0) {
                    LOGW("control", "controller '%s': evaluation failed (NaN or runtime "
                                    "error) - holding the previous outputs",
                         rt.desc.formula.c_str());
                }
            }
            rt.sinceRun = 0.0;
            rt.ran = true;
            ++rt.execs;
            executed = true;
            if (want) {
                rt.probeDirty = true;
                rt.probeTime = time_;
            }
            // 記録（時刻 = このステップの始まり = センサを読んだ時刻）。
            std::vector<double> row;
            row.reserve(1 + rt.inVals.size() + rt.outVals.size());
            row.push_back(time_);
            row.insert(row.end(), rt.inVals.begin(), rt.inVals.end());
            row.insert(row.end(), rt.outVals.begin(), rt.outVals.end());
            std::lock_guard<std::mutex> lk(mutex_);
            if (r < series_.size()) {
                Series& s = series_[r];
                s.rows.emplace_back(++seq_, std::move(row));
                const std::size_t width = std::max<std::size_t>(1, s.rows.back().second.size());
                const std::size_t maxRows = std::max(kMinRows, std::min(kMaxRows, kMaxSeriesValues / width));
                while (s.rows.size() > maxRows) s.rows.pop_front();
            }
        }
        applyOutputs(scene, rt, dt);
    }
    // 空気: このステップに書いた値（無ければ空 = 文書の値）。流体・車両の係はこの後に
    // 回るので、同じステップから効く。
    scene.setAirOverride(airWrites_);
    airSent_ = airWrites_.any();
    // 重力場: 書いた値（書くのをやめたステップに 1 回だけ文書の値へ戻す）。積分の前。
    {
        bool any = false;
        for (const double g : gravityWrites_) any = any || std::isfinite(g);
        if (any || gravitySent_) scene.setGravityOverride(gravityWrites_);
        gravitySent_ = any;
    }
    // 音源の音量・高さ（このステップに書いた分。書くのをやめた音源は文書の値へ戻す）。
    flushAudioWrites(scene);
    // AT: 制御器が今書いた入力で TCU を回し、このステップの荷重とクラッチの容量を与える
    // （積分はこの後 Chrono が剛体と一緒に）。
    applyTransmissions(scene, dt);
    // 式が書いたパラメータを EditorState へ（制御盤のスライダー・保存）。版が進むので
    // 次のステップで params_ を写し直す = 範囲で丸めた値がここへ戻る。
    if (!paramWrites_.empty()) {
        scene.editor().setParamValues(paramWrites_);
        paramWrites_.clear();
    }
    time_ += dt;
    // 評価回数・変数の値などの表示は実時間で 0.2 秒に 1 回（物理のレートに
    // よらない。以前の「64 ステップに 1 回」は 30 Hz のシーンで 2 秒おきだった）。
    if (executed || !trans_.empty()) {
        const auto now = std::chrono::steady_clock::now();
        // 検証が偽になったステップはすぐ（assert の一時停止で次の公開が来ないため）。
        if (assertFailed_ || now - lastStatus_ >= std::chrono::milliseconds(200)) {
            lastStatus_ = now;
            assertFailed_ = false;
            publishStatus();
        }
    }
}

// ---- 時系列の表（CSV）----------------------------------------------------------
bool ControlComponent::syncTables(Scene& scene) {
    const std::vector<ed::TableDesc> list = scene.editor().tables();
    bool changed = list.size() != tables_.size();
    std::vector<TableRuntime> next;
    next.reserve(list.size());
    for (std::size_t i = 0; i < list.size(); ++i) {
        const ed::TableDesc& d = list[i];
        // ファイルの今の更新時刻と大きさ（読めなければ 0 = 毎回読み直して理由を出す）。
        std::int64_t stamp = 0;
        std::uintmax_t bytes = 0;
        std::filesystem::path path;
        if (!d.file.empty()) {
            path = wizengine::utf8Path(wizengine::assetPath(d.file));
            std::error_code ec;
            const auto when = std::filesystem::last_write_time(path, ec);
            if (!ec) stamp = std::int64_t(when.time_since_epoch().count());
            const std::uintmax_t size = std::filesystem::file_size(path, ec);
            if (!ec) bytes = size;
        }
        // 設計値もファイルも同じなら読み直さない（再生時刻も続ける）。
        auto same = std::find_if(tables_.begin(), tables_.end(), [&](const TableRuntime& t) {
            return t.desc.name == d.name && t.desc.file == d.file && t.desc.rate == d.rate &&
                   t.desc.time == d.time && t.desc.loop == d.loop &&
                   t.desc.outside == d.outside && t.desc.columns == d.columns &&
                   t.error.empty() && stamp != 0 &&
                   t.stamp == stamp && t.bytes == bytes;
        });
        if (same != tables_.end()) {
            if (std::size_t(same - tables_.begin()) != i) changed = true;  // 並びが変わった
            next.push_back(std::move(*same));
            // 抜いた跡は二度と一致させない（同じ名前は 1 つだけなので名前を消せば足りる）。
            same->desc.name.clear();
            continue;
        }
        changed = true;
        TableRuntime t;
        t.desc = d;
        t.stamp = stamp;
        t.bytes = bytes;
        t.playTime = time_;
        // 同じ名前の表の中身が替わった: 再生時刻は続け、替わった回数を数える。
        for (const TableRuntime& old : tables_) {
            if (old.desc.name != d.name) continue;
            t.playTime = old.playTime;
            t.written = old.written;
            t.changes = old.changes + 1;
        }
        if (d.file.empty()) {
            t.error = "no file (file must be a .csv / .tsv / .txt path relative to assets/)";
        } else {
            std::vector<std::uint8_t> raw;
            std::string reason;
            if (!wizengine::readFileBytes(path, ctl::TableData::kMaxBytes, raw, reason)) {
                t.error = reason;
            } else {
                ctl::TableOptions opt;
                opt.rate = d.rate;
                opt.timeColumn = d.time;
                opt.loop = d.loop;
                opt.zeroOutside = d.outside == "zero";
                opt.columns = ed::tableColumnNames(d.columns);
                if (!t.data.parse(reinterpret_cast<const char*>(raw.data()), raw.size(), opt,
                                  t.error, t.warnings)) {
                    t.data = ctl::TableData{};
                }
            }
        }
        if (!t.error.empty()) {
            LOGW("control", "table '%s' (%s): %s - its signals read 0", d.name.c_str(),
                 d.file.c_str(), t.error.c_str());
        } else {
            std::string cols;
            for (const auto& n : t.data.columns()) cols += (cols.empty() ? "" : " ") + n;
            LOGI("control", "table '%s' (%s): %zu rows, %.3f s at %.4g Hz, columns: %s",
                 d.name.c_str(), d.file.c_str(), t.data.rows(), t.data.duration(),
                 t.data.rate(), cols.c_str());
        }
        for (const auto& w : t.warnings) {
            LOGW("control", "table '%s': %s", d.name.c_str(), w.c_str());
        }
        next.push_back(std::move(t));
    }
    tables_ = std::move(next);
    return changed;
}

void ControlComponent::rebindTables(Scene& scene) {
    for (Runtime& rt : runtimes_) {
        bool uses = false;
        for (const auto* list : {&rt.ins, &rt.outs}) {
            for (const Binding& b : *list) uses = uses || b.ref.source == ctl::Source::Table;
        }
        if (!uses) continue;
        // 前の表についての警告を捨てて、今の表で言い直す（bind が "table:" で始まる文を足す）。
        rt.warnings.erase(std::remove_if(rt.warnings.begin(), rt.warnings.end(),
                                         [](const std::string& w) {
                                             return w.rfind("table:", 0) == 0;
                                         }),
                          rt.warnings.end());
        const std::size_t before = rt.warnings.size();
        for (auto* list : {&rt.ins, &rt.outs}) {
            for (Binding& b : *list) {
                if (b.ref.source != ctl::Source::Table) continue;
                b.ok = false;
                b.table = b.tableCol = -1;
                bind(scene, rt, b, list == &rt.ins);
            }
        }
        for (std::size_t i = before; i < rt.warnings.size(); ++i) {
            LOGW("control", "controller '%s': %s", rt.desc.formula.c_str(), rt.warnings[i].c_str());
        }
    }
}

// ---- 作り直し -----------------------------------------------------------------
void ControlComponent::rebuild(Scene& scene) {
    const std::vector<ed::ControllerDesc> list = scene.editor().controllers();
    const std::vector<fml::FormulaGraphDesc> formulas = scene.editor().formulaAssets();
    std::vector<Runtime> next;
    next.reserve(list.size());
    for (std::size_t i = 0; i < list.size(); ++i) {
        const ed::ControllerDesc& c = list[i];
        const fml::FormulaGraphDesc* g = nullptr;
        for (const auto& f : formulas) {
            if (f.name == c.formula) g = &f;
        }
        const std::string sig = g ? fml::formulaSignature(*g) : std::string();
        // 中身が同じなら実行状態ごと引き継ぐ（周期・有効だけの変更、ノードの移動）。
        auto same = std::find_if(runtimes_.begin(), runtimes_.end(), [&](const Runtime& rt) {
            return rt.desc.formula == c.formula && rt.signature == sig && !sig.empty();
        });
        if (same != runtimes_.end()) {
            Runtime rt = std::move(*same);
            rt.desc = c;
            next.push_back(std::move(rt));
            continue;
        }
        Runtime rt;
        rt.desc = c;
        rt.signature = sig;
        if (!g) {
            rt.errors.push_back("formula \"" + c.formula + "\" does not exist");
        } else {
            compile(scene, rt, formulas);
        }
        for (const auto& e : rt.errors) {
            LOGW("control", "controller '%s': %s", c.formula.c_str(), e.c_str());
        }
        for (const auto& w : rt.warnings) {
            LOGI("control", "controller '%s': %s", c.formula.c_str(), w.c_str());
        }
        if (rt.instance) {
            LOGI("control", "controller '%s': %zu inputs, %zu outputs, period %s (%s)",
                 c.formula.c_str(), rt.ins.size(), rt.outs.size(),
                 c.period > 0.0 ? (std::to_string(c.period) + " s").c_str() : "every step",
                 rt.instance->backend());
        }
        next.push_back(std::move(rt));
    }
    runtimes_ = std::move(next);
    {
        // 記録の列は制御器の並びと 1 対 1。列の名前が変わった制御器は記録を
        // やり直す（同じなら続ける = 周期を変えてもグラフが途切れない）。
        std::lock_guard<std::mutex> lk(mutex_);
        std::vector<Series> s(runtimes_.size());
        for (std::size_t i = 0; i < runtimes_.size(); ++i) {
            s[i].formula = runtimes_[i].desc.formula;
            s[i].names = runtimes_[i].inNames;
            s[i].names.insert(s[i].names.end(), runtimes_[i].outNames.begin(),
                              runtimes_[i].outNames.end());
            for (auto& old : series_) {
                if (old.formula == s[i].formula && old.names == s[i].names) {
                    s[i].rows = std::move(old.rows);
                    break;
                }
            }
        }
        series_ = std::move(s);
    }
    publishStatus();
}

void ControlComponent::compile(Scene& scene, Runtime& rt,
                               const std::vector<fml::FormulaGraphDesc>& formulas) {
    const fml::FormulaGraphDesc* g = nullptr;
    for (const auto& f : formulas) {
        if (f.name == rt.desc.formula) g = &f;
    }
    if (!g) return;
    // 入出力の名前はグラフの in / out ノードから（ノード id 順、重複なし）。
    std::vector<const fml::FormulaNodeDesc*> nodes;
    for (const auto& n : g->nodes) nodes.push_back(&n);
    std::sort(nodes.begin(), nodes.end(),
              [](const fml::FormulaNodeDesc* a, const fml::FormulaNodeDesc* b) {
                  return a->id < b->id;
              });
    for (const fml::FormulaNodeDesc* n : nodes) {
        if (n->name.empty()) {
            if (n->kind == "in" || n->kind == "out") {
                rt.warnings.push_back(n->kind + " node " + std::to_string(n->id) +
                                      " has no name - ignored");
            }
            continue;
        }
        if (n->kind != "in" && n->kind != "out") continue;
        std::vector<std::string>& list = n->kind == "in" ? rt.inNames : rt.outNames;
        if (std::find(list.begin(), list.end(), n->name) == list.end()) {
            list.push_back(n->name);
        }
    }
    rt.program = fml::FormulaProgram::compile(*g, rt.inNames, rt.outNames, rt.errors,
                                              rt.warnings);
    if (!rt.program) return;
    std::string err;
    if (lua_) rt.instance = lua_->instantiate(rt.program, err);
    if (!rt.instance) {
        if (lua_) rt.warnings.push_back("LuaJIT: " + err + " - using the interpreter");
        rt.instance = rt.program->interpret();
    }
    rt.ins.resize(rt.inNames.size());
    rt.outs.resize(rt.outNames.size());
    for (std::size_t i = 0; i < rt.inNames.size(); ++i) {
        std::string e;
        if (!ctl::parseSensor(rt.inNames[i], rt.ins[i].ref, e)) {
            rt.warnings.push_back(e + " - reads 0");
            continue;
        }
        bind(scene, rt, rt.ins[i], true);
    }
    for (std::size_t i = 0; i < rt.outNames.size(); ++i) {
        std::string e;
        if (!ctl::parseActuator(rt.outNames[i], rt.outs[i].ref, e)) {
            rt.warnings.push_back(e + " - ignored");
            continue;
        }
        bind(scene, rt, rt.outs[i], false);
    }
    rt.inVals.assign(rt.inNames.size(), 0.0);
    rt.outVals.assign(rt.outNames.size(), 0.0);
}

void ControlComponent::bind(Scene& scene, Runtime& rt, Binding& b, bool sensor) {
    const ctl::SignalRef& r = b.ref;
    const std::string label = std::string(sourceName(r.source)) + ":" + r.target;
    switch (r.source) {
        case ctl::Source::Time:
        case ctl::Source::Scope:
            b.ok = true;
            return;
        case ctl::Source::Param: {
            // 値は毎ステップ名前で引く（params_ の写し）。後からパラメータを
            // 足しても読めるように ok にしておき、今無いことだけ伝える。
            b.ok = true;
            bool found = false;
            for (const auto& p : scene.editor().params()) found = found || p.name == r.target;
            if (!found) {
                rt.warnings.push_back(label + ": no parameter with that name - " +
                                      (sensor ? "reads 0" : "ignored") +
                                      " (add <param name=\"" + r.target + "\"> in <control>)");
            }
            return;
        }
        case ctl::Source::Var:
            b.ok = true;  // 宣言は要らない（最初に書くまでは 0）
            return;
        case ctl::Source::Key:
        case ctl::Source::Scene:
        case ctl::Source::Drive:
            b.ok = true;  // 名前は parse で確かめ済み
            return;
        case ctl::Source::Ui: {
            // ui:<Canvas>:<要素>.<性質>。Canvas は名前で引いて番号を覚える（組み直すまで）。
            const std::string canvasName = r.target.substr(0, r.target.find(':'));
            b.uiElement = r.target.substr(r.target.find(':') + 1);
            const wizengine::ui::PropInfo* info =
                sensor ? nullptr : wizengine::ui::propFromName(r.sub);
            using PT = wizengine::ui::PropType;
            if (sensor) {
                // 読めるのは clicks だけ（parseSensor が見ている）。性質は引かない。
            } else if (!info || !(info->spec.type == PT::Number || info->spec.type == PT::Int ||
                           info->spec.type == PT::Bool)) {
                rt.errors.push_back("ui:" + r.target + "." + r.sub +
                                    ": not a number / true-false UI property (visible alpha "
                                    "enabled fontSize outline wrap)");
                return;
            }
            if (info) {
                b.uiProp = int(info->id);
                b.uiBool = info->spec.type == PT::Bool;
            }
            const auto snap = scene.ui().snapshot();
            for (std::size_t i = 0; i < snap.canvases.size(); ++i) {
                const wizengine::ui::CanvasDesc* c = snap.liveCanvas(int(i));
                if (c && wizengine::ui::sameName(c->name, canvasName)) {
                    b.uiCanvas = int(i);
                    bool found = false;
                    for (const auto& e : snap.elementsOf(*c)) {
                        found = found || wizengine::ui::sameName(e.name, b.uiElement);
                    }
                    if (!found) {
                        rt.warnings.push_back("ui:" + r.target + ": canvas \"" + canvasName +
                                              "\" has no element named \"" + b.uiElement +
                                              "\" - ignored");
                    }
                    break;
                }
            }
            if (b.uiCanvas < 0) {
                rt.warnings.push_back("ui:" + r.target + ": no canvas named \"" + canvasName +
                                      "\" - ignored");
            }
            b.ok = true;
            return;
        }
        case ctl::Source::Shm: {
            // 共有メモリのチャンネル。無ければ作る（外のプログラムが後から開いても名前で引ける）。
            if (!shm_) {
                b.ok = true;  // 読むと 0・書いても捨てる（式は動かす）
                rt.warnings.push_back(label + ": shared memory is off - " +
                                      (sensor ? "reads 0" : "ignored") +
                                      " (config.json sharedMemory.enabled)");
                return;
            }
            std::string why;
            b.shm = shm_->channel(r.target, true, &why);
            if (b.shm < 0) {
                rt.errors.push_back(label + ": " + why);
                return;
            }
            b.ok = true;
            return;
        }
        case ctl::Source::Air:
        case ctl::Source::Gravity:
            b.ok = true;  // シーンに 1 つ（量の名前は parse で確かめ済み）
            return;
        case ctl::Source::Ray:
            b.ok = true;  // 宣言は要らない（var: と同じ。量の名前は parse で確かめ済み）
            return;
        case ctl::Source::Hand:
            b.ok = true;
            return;
        case ctl::Source::View: {
            // カメラは走らせながら足せるので、無いスロットも ok にして読むときに見る。
            b.ok = ctl::viewSlot(r.target, b.view);
            if (b.view < 0 || scene.cameraActive(std::size_t(b.view))) return;
            const std::string w = label + ": no camera in that slot - reads 0 (qw = 1)";
            if (std::find(rt.warnings.begin(), rt.warnings.end(), w) == rt.warnings.end()) {
                rt.warnings.push_back(w);  // x y z を別々に読んでも 1 回
            }
            return;
        }
        case ctl::Source::Contact: {
            // contact:<a>:<b>.enabled。名前はオブジェクトの name、world は地面（-1）。
            const std::size_t slash = r.target.find(':');
            const std::string names[2] = {r.target.substr(0, slash), r.target.substr(slash + 1)};
            if (sensor) {
                // touching: 名前のオブジェクトが無ければ、名前がその文字で始まる物を全部 1 つの組にする。
                for (int k = 0; k < 2; ++k) {
                    std::vector<int>& side = b.contactSide[k];
                    side.clear();
                    if (names[k] == "world") {
                        side.push_back(-1);
                        continue;
                    }
                    for (std::size_t i = 0; i < scene.objectCount(); ++i) {
                        const GameObject& o = scene.object(i);
                        if (o.alive && o.desc.name == names[k]) side.push_back(int(i));
                    }
                    if (side.empty()) {
                        for (std::size_t i = 0; i < scene.objectCount(); ++i) {
                            const GameObject& o = scene.object(i);
                            if (o.alive && o.desc.name.compare(0, names[k].size(), names[k]) == 0)
                                side.push_back(int(i));
                        }
                    }
                    if (side.empty()) {
                        rt.warnings.push_back(label + ": no object named (or starting with) \"" + names[k] +
                                              "\" - reads 0");
                        return;
                    }
                }
                b.ok = true;
                return;
            }
            int idx[2] = {-1, -1};
            for (int k = 0; k < 2; ++k) {
                if (names[k] == "world") continue;
                int found = -1;
                for (std::size_t i = 0; i < scene.objectCount(); ++i) {
                    const GameObject& o = scene.object(i);
                    if (o.alive && o.desc.name == names[k]) {
                        found = int(i);
                        break;
                    }
                }
                if (found < 0) {
                    rt.warnings.push_back(label + ": no object named \"" + names[k] + "\" - ignored");
                    return;
                }
                idx[k] = found;
            }
            if (idx[0] == idx[1]) {
                rt.warnings.push_back(label + ": the two names are the same object - ignored");
                return;
            }
            b.object = idx[0];
            b.object2 = idx[1];
            b.ok = true;
            return;
        }
        case ctl::Source::Table: {
            for (std::size_t i = 0; i < tables_.size(); ++i) {
                const TableRuntime& t = tables_[i];
                if (t.desc.name != r.target) continue;
                b.table = int(i);
                if (!sensor && r.sub == "open") {
                    b.tableCol = kTableOpen;
                    b.ok = true;
                    return;
                }
                if (!sensor || r.sub == "time") {
                    b.tableCol = kTableTime;  // 再生時刻は表が読めていなくても持つ
                    b.ok = true;
                    return;
                }
                if (r.sub == "changes") {
                    b.tableCol = kTableChanges;
                    b.ok = true;
                    return;
                }
                if (!t.error.empty()) {
                    rt.warnings.push_back(label + ": the table could not be loaded (" + t.error +
                                          ") - reads 0");
                    return;
                }
                if (r.sub == "duration") {
                    b.tableCol = kTableDuration;
                    b.ok = true;
                    return;
                }
                const int col = t.data.findColumn(r.sub);
                if (col < 0) {
                    std::string list;
                    for (const auto& n : t.data.columns()) list += (list.empty() ? "" : " ") + n;
                    rt.warnings.push_back(label + "." + r.sub + ": no such column - reads 0 "
                                          "(columns: " + list + " time duration)");
                    return;
                }
                if (t.data.column(r.sub) < 0) {
                    rt.warnings.push_back(label + "." + r.sub + ": using the column \"" +
                                          t.data.columns()[std::size_t(col)] + "\"");
                }
                b.tableCol = col;
                b.ok = true;
                return;
            }
            rt.warnings.push_back(label + ": no table with that name - " +
                                  (sensor ? "reads 0" : "ignored") +
                                  " (add <table name=\"" + r.target + "\" file=\"...csv\"> in <control>)");
            return;
        }
        case ctl::Source::Transmission: {
            for (std::size_t i = 0; i < trans_.size(); ++i) {
                if (trans_[i].name != r.target) continue;
                if (!trans_[i].running) {
                    rt.warnings.push_back(label + ": the transmission is not running (" +
                                          trans_[i].error + ") - " +
                                          (sensor ? "reads 0" : "ignored"));
                    return;
                }
                namespace at = wizengine::transmission;
                const at::AtDesc& td = trans_[i].driveline->desc();
                const int q = sensor ? at::atSensorId(td, r.sub) : at::atInputId(r.sub);
                if (q < 0) {
                    std::string list;
                    const auto names = sensor ? at::atSensorNames(td) : at::atInputNames();
                    for (const auto& n : names) list += (list.empty() ? "" : " ") + n;
                    rt.warnings.push_back(label + "." + r.sub + ": unknown " +
                                          (sensor ? "sensor" : "input") + " (" + list + ")");
                    return;
                }
                b.trans = int(i);
                b.transQty = q;
                b.ok = true;
                return;
            }
            rt.warnings.push_back(label + ": no transmission with that name - " +
                                  (sensor ? "reads 0" : "ignored") +
                                  " (add <transmission name=\"" + r.target + "\"> in <control>)");
            return;
        }
        case ctl::Source::Body:
        case ctl::Source::Vehicle: {
            // 物理スレッドはオブジェクト一覧の唯一の書き手なのでロックは要らない。
            int found = -1, count = 0;
            for (std::size_t i = 0; i < scene.objectCount(); ++i) {
                const GameObject& o = scene.object(i);
                if (!o.alive || o.desc.name != r.target) continue;
                if (found < 0) found = int(i);
                ++count;
            }
            if (found < 0) {
                rt.warnings.push_back(label + ": no object with that name - " +
                                      (sensor ? "reads 0" : "ignored"));
                return;
            }
            if (count > 1) {
                rt.warnings.push_back(label + ": " + std::to_string(count) +
                                      " objects share the name - using #" +
                                      std::to_string(found));
            }
            if (r.source == ctl::Source::Vehicle && !scene.object(std::size_t(found)).desc.hasVehicle) {
                rt.warnings.push_back(label + ": the object is not a vehicle - " +
                                      (sensor ? "reads 0" : "ignored"));
                return;
            }
            if (r.source == ctl::Source::Vehicle && !vehicles_) return;
            b.object = found;
            b.ok = true;
            return;
        }
        case ctl::Source::Emitter: {
            const auto emitters = scene.editor().emitters();
            for (std::size_t i = 0; i < emitters.size(); ++i) {
                if (emitters[i].name != r.target) continue;
                b.emitter = int(i);
                b.ok = effects_ != nullptr;
                return;
            }
            rt.warnings.push_back(label + ": no emitter with that name - ignored "
                                  "(add <emitter name=\"" + r.target + "\"> in <worldbody>)");
            return;
        }
        case ctl::Source::Audio: {
            const auto sources = scene.editor().audioSources();
            if (r.sub == "group") {
                for (std::size_t i = 0; i < sources.size(); ++i) {
                    if (sources[i].group == r.target) b.audioGroup.emplace_back(int(i), sources[i].volume);
                }
                b.ok = !b.audioGroup.empty();
                if (!b.ok) {
                    rt.warnings.push_back(label + ": no audio source in that group - ignored "
                                          "(add group=\"" + r.target + "\" to <audiosource>)");
                }
                return;
            }
            for (std::size_t i = 0; i < sources.size(); ++i) {
                if (sources[i].name != r.target) continue;
                b.audio = int(i);
                b.ok = true;
                return;
            }
            rt.warnings.push_back(label + ": no audio source with that name - ignored "
                                  "(add <audiosource name=\"" + r.target + "\"> in <worldbody>)");
            return;
        }
        case ctl::Source::Shaft:
            // 約束 v52。網はジョイントを張り直すたびに張り直されるので、名前は読む・書くたびに引く。
            b.ok = true;
            return;
        case ctl::Source::Joint: {
            const auto joints = scene.editor().joints();
            for (std::size_t j = 0; j < joints.size(); ++j) {
                if (joints[j].name != r.target) continue;
                b.joint = int(j);
                b.ok = true;
                if (!sensor && r.quantity == ctl::Quantity::Target &&
                    joints[j].motor == ed::MotorMode::None) {
                    rt.warnings.push_back(label + ": the joint has no motor - "
                                          "set motor=\"speed|position|force\" to drive it");
                    b.ok = false;
                }
                return;
            }
            rt.warnings.push_back(label + ": no joint with that name - " +
                                  (sensor ? "reads 0" : "ignored"));
            return;
        }
    }
}

// ---- 組ごとの置き直し（<jump>）---------------------------------------------------
// 時刻に達した <jump> を 1 回だけ行う: 基準の体が目標の姿勢になる剛体変換 D を組の全部に掛け、
// 速度・角速度を D の回転で回す（体の座標で見た速度を保つ）。速度は置く前に読む（placeBody は 0 にする）。
void ControlComponent::applyJumps(Scene& scene) {
    if (jumps_.empty()) return;
    PhysicsWorld& physics = scene.physics();
    auto find = [&](const std::string& name) -> int {
        for (std::size_t i = 0; i < scene.objectCount(); ++i) {
            const GameObject& o = scene.object(i);
            if (o.alive && o.physId != GameObject::kInvalidId && o.desc.name == name) return int(i);
        }
        return -1;
    };
    for (std::size_t k = 0; k < jumps_.size(); ++k) {
        const ed::JumpDesc& j = jumps_[k];
        if (jumpDone_[k] || time_ + 1e-9 < j.time) continue;
        jumpDone_[k] = 1;
        const int ref = find(j.ref);
        if (ref < 0) {
            LOGW("control", "<jump ref=\"%s\">: no body with that name - ignored", j.ref.c_str());
            continue;
        }
        std::vector<int> group{ref};
        std::size_t at = 0;
        while (at < j.bodies.size()) {
            const std::size_t b = j.bodies.find_first_not_of(" \t,", at);
            if (b == std::string::npos) break;
            const std::size_t e = j.bodies.find_first_of(" \t,", b);
            const std::string name = j.bodies.substr(b, e == std::string::npos ? std::string::npos : e - b);
            at = e == std::string::npos ? j.bodies.size() : e;
            const int id = find(name);
            if (id < 0) {
                LOGW("control", "<jump ref=\"%s\">: no body named \"%s\" - skipped", j.ref.c_str(),
                     name.c_str());
                continue;
            }
            if (std::find(group.begin(), group.end(), id) == group.end()) group.push_back(id);
        }
        const BodyTransform rt = physics.bodyTransform(scene.object(std::size_t(ref)).physId);
        const chrono::ChVector3d refPos(rt.px, rt.py, rt.pz);
        const chrono::ChQuaternion<> refRot(rt.qw, rt.qx, rt.qy, rt.qz);
        const chrono::ChVector3d target(j.pos.x, j.pos.y, j.pos.z);
        const chrono::ChQuaternion<> targetRot(j.quat[0], j.quat[1], j.quat[2], j.quat[3]);
        const chrono::ChQuaternion<> d = targetRot * refRot.GetConjugate();
        struct Moved {
            std::size_t phys;
            chrono::ChVector3d pos, v, w;
            chrono::ChQuaternion<> rot;
            bool fixed;
        };
        std::vector<Moved> moved;
        for (const int id : group) {
            const std::size_t phys = scene.object(std::size_t(id)).physId;
            const BodyTransform t = physics.bodyTransform(phys);
            Moved m;
            m.phys = phys;
            m.pos = target + d.Rotate(chrono::ChVector3d(t.px, t.py, t.pz) - refPos);
            m.rot = d * chrono::ChQuaternion<>(t.qw, t.qx, t.qy, t.qz);
            m.rot.Normalize();
            m.v = d.Rotate(physics.bodyVelocity(phys));
            m.w = d.Rotate(physics.bodyAngularVelocity(phys));
            m.fixed = physics.bodyFixed(phys);
            moved.push_back(m);
        }
        for (const Moved& m : moved) {
            physics.placeBody(m.phys, m.pos, m.rot);
            if (!m.fixed) physics.setBodyVelocity(m.phys, m.v, m.w);
        }
        LOGI("control", "jump at t=%.4f: %zu bodies moved with \"%s\"", time_, moved.size(),
             j.ref.c_str());
    }
}

// ---- センサ -------------------------------------------------------------------
ctl::BodyState ControlComponent::bodyState(Scene& scene, int object) {
    ctl::BodyState s;  // 地面（-1）・消えた物は単位姿勢で静止
    if (object < 0 || std::size_t(object) >= scene.objectCount()) return s;
    const GameObject& o = scene.object(std::size_t(object));
    if (!o.alive || o.physId == GameObject::kInvalidId) return s;
    PhysicsWorld& physics = scene.physics();
    const BodyTransform t = physics.bodyTransform(o.physId);
    s.p = ctl::Vec3{t.px, t.py, t.pz};
    s.q = ctl::Quat{t.qw, t.qx, t.qy, t.qz};
    s.v = toVec(physics.bodyVelocity(o.physId));
    s.w = toVec(physics.bodyAngularVelocity(o.physId));
    return s;
}

// センサを読む間だけの bodyState の覚え（onPhysicsStep が制御器ごとに、読む前と読んだ後に
// 空にする）。値で返す（覚えが伸びると中の参照は動く）。
ctl::BodyState ControlComponent::sensorBodyState(Scene& scene, int object) {
    for (const auto& kv : sensorBodies_) {
        if (kv.first == object) return kv.second;
    }
    const ctl::BodyState s = bodyState(scene, object);
    sensorBodies_.emplace_back(object, s);
    return s;
}

double ControlComponent::readSensor(Scene& scene, const Binding& b) {
    const ctl::SignalRef& r = b.ref;
    switch (r.source) {
        case ctl::Source::Time: return time_;
        case ctl::Source::Body:
            return ctl::bodyQuantity(r.quantity, sensorBodyState(scene, b.object));
        case ctl::Source::Shaft:  // 約束 v52: 直前の物理のパスの終わりの軸の値（名前の無い軸は 0）
            return scene.shaftReading(scene.shaftIndexOf(r.target), r.quantity == ctl::Quantity::ShaftAngle);
        case ctl::Source::Joint: {
            if (r.quantity == ctl::Quantity::Force || r.quantity == ctl::Quantity::Torque) {
                if (!jointStatsFetched_) {
                    jointStatsFetched_ = true;
                    const auto stats = scene.jointStats();
                    jointForce_.assign(stats.size(), 0.0);
                    jointTorque_.assign(stats.size(), 0.0);
                    for (std::size_t i = 0; i < stats.size(); ++i) {
                        jointForce_[i] = stats[i].force;
                        jointTorque_[i] = stats[i].torque;
                    }
                }
                const auto& v = r.quantity == ctl::Quantity::Force ? jointForce_ : jointTorque_;
                return std::size_t(b.joint) < v.size() ? v[std::size_t(b.joint)] : 0.0;
            }
            auto res = jointResults_.find(b.joint);
            if (res == jointResults_.end()) {
                const auto m = joints_.find(b.joint);
                if (m == joints_.end() || std::size_t(b.joint) >= jointEnds_.size()) return 0.0;
                const auto& ends = jointEnds_[std::size_t(b.joint)];
                res = jointResults_
                          .emplace(b.joint, m->second.measure(sensorBodyState(scene, ends.first),
                                                              sensorBodyState(scene, ends.second)))
                          .first;
            }
            switch (r.quantity) {
                case ctl::Quantity::Angle: return res->second.angle;
                case ctl::Quantity::Rate: return res->second.rate;
                case ctl::Quantity::Pos: return res->second.pos;
                case ctl::Quantity::Vel: return res->second.vel;
                default: return 0.0;
            }
        }
        case ctl::Source::Vehicle: {
            veh::VehicleTelemetry tm;
            if (!vehicles_ || !vehicles_->telemetry(std::size_t(b.object), tm)) return 0.0;
            switch (r.quantity) {
                case ctl::Quantity::VehSpeed: return tm.speed;
                case ctl::Quantity::Rpm: return tm.rpm;
                case ctl::Quantity::Gear: return double(tm.gear);
                default: return 0.0;
            }
        }
        case ctl::Source::Transmission:
            if (std::size_t(b.trans) >= trans_.size() || !trans_[std::size_t(b.trans)].running) {
                return 0.0;
            }
            return wizengine::transmission::atSensor(trans_[std::size_t(b.trans)].driveline->readout(),
                                                     b.transQty);
        case ctl::Source::Scope: return 0.0;
        case ctl::Source::Emitter: return 0.0;
        case ctl::Source::Audio: return 0.0;
        case ctl::Source::Param: {
            // 置き場を覚えていればそこから（毎回名前で引かない）。無い間は覚えない =
            // 後から足されたら次に引いたときに見つかる。
            if (b.slot && b.slotEpoch == paramsEpoch_) return *b.slot;
            const auto it = params_.find(r.target);
            if (it == params_.end()) return 0.0;
            b.slot = &it->second;
            b.slotEpoch = paramsEpoch_;
            return it->second;
        }
        case ctl::Source::Var: {
            if (b.slot && b.slotEpoch == varsEpoch_) return *b.slot;
            const auto it = vars_.find(r.target);
            if (it == vars_.end()) return 0.0;
            b.slot = &it->second;
            b.slotEpoch = varsEpoch_;
            return it->second;
        }
        case ctl::Source::Shm:
            return shm_ && b.shm >= 0 ? shm_->read(b.shm) : 0.0;
        case ctl::Source::Key: {
            if (r.sub == "down") return heldKeys_.count(r.target) ? 1.0 : 0.0;
            const auto it = keys_.find(r.target);
            return it == keys_.end() ? 0.0 : it->second;
        }
        case ctl::Source::Drive: {
            if (!vehicles_) return 0.0;
            const VehicleComponent::DriveInput in = vehicles_->driveInput();
            if (r.sub == "throttle") return in.throttle;
            if (r.sub == "brake") return in.brake;
            if (r.sub == "steer") return in.steer;
            return in.handbrake;
        }
        case ctl::Source::Scene: return 0.0;  // アクチュエータだけ
        case ctl::Source::Ui: {
            const auto it = uiClicks_.find({b.uiCanvas, b.uiElement});
            return it == uiClicks_.end() ? 0.0 : it->second;
        }
        case ctl::Source::Table: {
            if (std::size_t(b.table) >= tables_.size()) return 0.0;
            const TableRuntime& t = tables_[std::size_t(b.table)];
            if (b.tableCol == kTableTime) return t.playTime;
            if (b.tableCol == kTableDuration) return t.data.duration();
            if (b.tableCol == kTableChanges) return double(t.changes);
            return t.data.sample(b.tableCol, t.playTime);
        }
        case ctl::Source::Air:
            // ステップの始めの空気（前のステップに書いた上書き込み）。
            if (!airFetched_) {
                airFetched_ = true;
                airState_ = scene.airNow();
            }
            return airQuantity(airState_, r.sub);
        case ctl::Source::Gravity:
            // ステップの始めの場（前のステップに書いた上書き込み）。
            return scene.gravityFieldNow(gravityIndex(r.sub));
        case ctl::Source::Ray:
            return readRay(scene, r.target, r.sub);
        case ctl::Source::View: return readView(scene, b.view, r.quantity);
        case ctl::Source::Hand: return readHand(scene, r.target == "right" ? 1 : 0, r.quantity);
        case ctl::Source::Contact: {
            // touching: 直前の物理ステップの接触の組に、両側の組の 1 つずつが入っているか
            if (!contactPairsFetched_) {
                contactPairsFetched_ = true;
                contactPairs_ = scene.physics().activeContactPairs();
            }
            std::vector<std::size_t> ids[2];
            for (int k = 0; k < 2; ++k) {
                for (int o : b.contactSide[k]) {
                    const std::size_t id = scene.bodyPhysId(o);
                    if (id != GameObject::kInvalidId) ids[k].push_back(id);
                }
            }
            auto has = [](const std::vector<std::size_t>& v, std::size_t id) {
                return std::find(v.begin(), v.end(), id) != v.end();
            };
            for (const auto& pr : contactPairs_) {
                if ((has(ids[0], pr.first) && has(ids[1], pr.second)) ||
                    (has(ids[0], pr.second) && has(ids[1], pr.first)))
                    return 1.0;
            }
            return 0.0;
        }
    }
    return 0.0;
}

// ray:<名前>.<量>: 今の線分で当て（このステップで線分が変わっていなければ前の結果）、量を返す。
double ControlComponent::readRay(Scene& scene, const std::string& name, const std::string& qty) {
    RayState& s = rays_[name];
    // 開始・Reset の後にまだ一度も書いていない線分は当てない（既定の線分で偽の当たりを返さない。
    // 制御器は入力を読んでから出力を書くので、最初のステップの最初の読みはこれに当たる）。
    if (!s.written) return 0.0;
    if (!s.cast) {
        s.cast = true;
        s.hit = false;
        RayResult res;
        const chrono::ChVector3d o(s.o[0], s.o[1], s.o[2]);
        const chrono::ChVector3d d(s.d[0], s.d[1], s.d[2]);
        if (std::isfinite(s.len) && s.len > 0.0 && scene.physics().rayCast(o, d, s.len, res)) {
            s.hit = true;
            const double v[7] = {res.distance, res.px, res.py, res.pz, res.nx, res.ny, res.nz};
            for (int i = 0; i < 7; ++i) s.res[i] = v[i];
        }
    }
    if (qty == "hit") return s.hit ? 1.0 : 0.0;
    if (!s.hit) return 0.0;
    static const char* const kNames[7] = {"dist", "px", "py", "pz", "nx", "ny", "nz"};
    for (int i = 0; i < 7; ++i) {
        if (qty == kNames[i]) return s.res[i];
    }
    return 0.0;
}

double ControlComponent::readView(Scene& scene, int slot, ctl::Quantity q) {
    if (slot < 0) {
        if (viewerSlot_ < 0) viewerSlot_ = int(scene.viewerCamera());
        slot = viewerSlot_;
    } else if (!scene.cameraActive(std::size_t(slot))) {
        return q == ctl::Quantity::Qw ? 1.0 : 0.0;
    }
    ViewSample& s = views_[slot];
    if (!s.read) {
        s.read = true;
        Scene::ViewPose p;
        if (scene.viewPose(std::size_t(slot), p)) {
            for (int k = 0; k < 3; ++k) s.pos[k] = p.pos[k];
            s.hmd = p.hmd;
            if (p.rotValid) {
                for (int k = 0; k < 4; ++k) s.rot[k] = p.rot[k];
            }
        }
    }
    switch (q) {
        case ctl::Quantity::X: return s.pos[0];
        case ctl::Quantity::Y: return s.pos[1];
        case ctl::Quantity::Z: return s.pos[2];
        case ctl::Quantity::Qw: return s.rot[0];
        case ctl::Quantity::Qx: return s.rot[1];
        case ctl::Quantity::Qy: return s.rot[2];
        case ctl::Quantity::Qz: return s.rot[3];
        case ctl::Quantity::Hmd: return s.hmd ? 1.0 : 0.0;
        default: return 0.0;
    }
}

double ControlComponent::readHand(Scene& scene, int hand, ctl::Quantity q) {
    if (!handsRead_) {
        handsRead_ = true;
        scene.handPoses(hands_);
    }
    const Scene::HandPose& h = hands_[hand];
    switch (q) {
        case ctl::Quantity::Tracked: return h.tracked ? 1.0 : 0.0;
        case ctl::Quantity::X: return h.pos[0];
        case ctl::Quantity::Y: return h.pos[1];
        case ctl::Quantity::Z: return h.pos[2];
        case ctl::Quantity::Qw: return h.rot[0];
        case ctl::Quantity::Qx: return h.rot[1];
        case ctl::Quantity::Qy: return h.rot[2];
        case ctl::Quantity::Qz: return h.rot[3];
        case ctl::Quantity::Vx: return h.vel[0];
        case ctl::Quantity::Vy: return h.vel[1];
        case ctl::Quantity::Vz: return h.vel[2];
        case ctl::Quantity::Grab: return h.grab ? 1.0 : 0.0;
        default: return 0.0;
    }
}

// イベントのアクション setVar。物理の後に走るので、制御器は次のステップで読む。
void ControlComponent::onEventVar(Scene&, const std::string& name, double value, bool add) {
    double& v = vars_[name];  // 要素を足しても、覚えてある置き場（Binding::slot）は動かない
    v = add ? v + value : value;
}

// ---- アクチュエータ -----------------------------------------------------------
// このステップに書いた audio:<名前>.volume / pitch を Scene へ。前のステップまで書いていて
// 今回書かなかった音源は上書きを消す（= 文書の値）。範囲は Scene が丸めない値をそのまま
// 渡すので、ここで丸める（音量 0..4、高さ 0.05..4 = AudioTypes.h の clampAudioSource と同じ）。
void ControlComponent::flushAudioWrites(Scene& scene) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const int i : audioOverridden_) {
        if (audioWrites_.find(i) == audioWrites_.end()) scene.setAudioOverride(i, nan, nan);
    }
    audioOverridden_.clear();
    for (const auto& kv : audioWrites_) {
        double vol = kv.second.volume, pitch = kv.second.pitch;
        if (std::isfinite(vol)) vol = std::max(0.0, std::min(4.0, vol));
        if (std::isfinite(pitch)) pitch = std::max(0.05, std::min(4.0, pitch));
        scene.setAudioOverride(kv.first, vol, pitch);
        audioOverridden_.insert(kv.first);
    }
    audioWrites_.clear();
}

void ControlComponent::applyOutputs(Scene& scene, Runtime& rt, double dt) {
    PhysicsWorld& physics = scene.physics();
    // 番号ごとの下書き（力・速度の書き込み・運転）。入れ物はメンバを使い回す（制御器ごと・
    // ステップごとに map を 3 つ作らない）。番号の昇順に並べた表で、引き方（無ければ既定値で
    // 足す）も歩く順（番号の昇順）も std::map と同じ。
    using Load = OutLoad;
    using VelWrite = OutVelWrite;  // 速度の書き込み（body:<名前>.vx.. wz）。書いた成分だけ置き換える。
    using Drive = OutDrive;
    std::vector<std::pair<int, Load>>& loads = outLoads_;
    std::vector<std::pair<int, VelWrite>>& velWrites = outVelWrites_;
    std::vector<std::pair<int, Drive>>& drives = outDrives_;
    loads.clear();
    velWrites.clear();
    drives.clear();
    for (std::size_t i = 0; i < rt.outs.size(); ++i) {
        Binding& b = rt.outs[i];
        const double v = rt.outVals[i];
        if (!b.ok || !std::isfinite(v)) continue;
        switch (b.ref.source) {
            case ctl::Source::Shaft: {
                // 約束 v52: 毎刻み渡す（網を張り直すと文書の表に戻るので、同じ値でも省かない）。
                const int part = b.ref.quantity == ctl::Quantity::ShaftRatio    ? 0
                                 : b.ref.quantity == ctl::Quantity::ShaftTorque ? 1
                                                                                : 2;
                scene.setShaftPart(part, scene.shaftPartOf(part, b.ref.target), v);
                break;
            }
            case ctl::Source::Joint: {
                // 単位は SI のまま（文書の度 → rad の換算はしない。制御の信号は rad）。
                const std::size_t phys = scene.jointPhysId(std::size_t(b.joint));
                if (phys == PhysicsWorld::kInvalidJoint) break;
                if (b.ref.quantity == ctl::Quantity::Enabled) {
                    // 0.5 をまたいだときだけ切り替える（最初の評価は文書の状態と違うときだけ効く）。
                    const bool on = v > 0.5;
                    const bool was = b.applied ? b.lastApplied > 0.5
                                               : scene.editor().joints()[std::size_t(b.joint)].enabled;
                    if (was == on) {
                        b.applied = true;
                        b.lastApplied = v;
                        break;
                    }
                    physics.setJointEnabled(phys, on);
                    b.applied = true;
                    b.lastApplied = v;
                    break;
                }
                if (b.applied && b.lastApplied == v) break;  // 同じ値は渡し直さない
                if (physics.setJointMotorTarget(phys, v)) {
                    b.applied = true;
                    b.lastApplied = v;
                }
                break;
            }
            case ctl::Source::Body: {
                // 荷重の表と体の状態は力・トルクの出力のときだけ作る（enabled・kinematic・速度などの
                // 出力が数万ある制御器で、毎刻み全部の体の姿勢と速度を読まないため）。
                const ctl::Quantity q = b.ref.quantity;
                const bool isLoad = q == ctl::Quantity::Fx || q == ctl::Quantity::Fy || q == ctl::Quantity::Fz ||
                                    q == ctl::Quantity::Tx || q == ctl::Quantity::Ty || q == ctl::Quantity::Tz ||
                                    q == ctl::Quantity::LFx || q == ctl::Quantity::LFy || q == ctl::Quantity::LFz ||
                                    q == ctl::Quantity::LTx || q == ctl::Quantity::LTy || q == ctl::Quantity::LTz;
                if (isLoad && v == 0.0) break;  // 0 の力は足しても変わらない（表に入れない）
                Load dummy;
                Load& l = isLoad ? slotFor(loads, b.object) : dummy;
                // 姿勢はローカルの量（lfx.. ltz）のときだけ要る。ワールドの力・速度の
                // 書き込みでは物理へ問い合わせない。
                auto local = [&](double x, double y, double z) {
                    const ctl::BodyState s = bodyState(scene, b.object);
                    return ctl::rotate(s.q, ctl::Vec3{x, y, z});
                };
                switch (b.ref.quantity) {
                    case ctl::Quantity::Fx: l.force.x += v; break;
                    case ctl::Quantity::Fy: l.force.y += v; break;
                    case ctl::Quantity::Fz: l.force.z += v; break;
                    case ctl::Quantity::Tx: l.torque.x += v; break;
                    case ctl::Quantity::Ty: l.torque.y += v; break;
                    case ctl::Quantity::Tz: l.torque.z += v; break;
                    case ctl::Quantity::LFx: l.force = l.force + local(v, 0, 0); break;
                    case ctl::Quantity::LFy: l.force = l.force + local(0, v, 0); break;
                    case ctl::Quantity::LFz: l.force = l.force + local(0, 0, v); break;
                    case ctl::Quantity::LTx: l.torque = l.torque + local(v, 0, 0); break;
                    case ctl::Quantity::LTy: l.torque = l.torque + local(0, v, 0); break;
                    case ctl::Quantity::LTz: l.torque = l.torque + local(0, 0, v); break;
                    case ctl::Quantity::Vx: case ctl::Quantity::Vy: case ctl::Quantity::Vz:
                    case ctl::Quantity::Wx: case ctl::Quantity::Wy: case ctl::Quantity::Wz: {
                        if (!std::isfinite(v)) break;
                        const int k = int(b.ref.quantity) - int(ctl::Quantity::Vx);
                        VelWrite& w = slotFor(velWrites, b.object);
                        w.has[k] = true;
                        w.v[k] = v;
                        break;
                    }
                    case ctl::Quantity::Enabled: {
                        // 0.5 をまたいだときだけ切り替える（最初の評価は今の状態と違うときだけ効く）。
                        const bool on = v > 0.5;
                        if (b.applied && (b.lastApplied > 0.5) == on) break;
                        const GameObject& o = scene.object(std::size_t(b.object));
                        if (!o.alive || o.physId == GameObject::kInvalidId) break;
                        physics.setBodyEnabled(o.physId, on);
                        b.applied = true;
                        b.lastApplied = v;
                        break;
                    }
                    case ctl::Quantity::Kinematic: {
                        // 0.5 をまたいだときだけ切り替える（最初の評価は今の状態と違うときだけ効く）。
                        // 1 = その刻みの速度 0 でその場に固める（力・接触では動かない）。0 = 力で動く物へ
                        // 戻す（速度は 0 から）。キネマティックへの切り替えは今の速度を引き継ぐので、先に 0 を書く。
                        const bool on = v > 0.5;
                        const GameObject& o = scene.object(std::size_t(b.object));
                        if (!o.alive || o.physId == GameObject::kInvalidId) break;
                        const bool was = b.applied ? b.lastApplied > 0.5 : physics.bodyKinematic(o.physId);
                        b.applied = true;
                        b.lastApplied = v;
                        if (was == on) break;
                        if (on) physics.setBodyVelocity(o.physId, chrono::ChVector3d(0, 0, 0), chrono::ChVector3d(0, 0, 0));
                        physics.setBodyKinematic(o.physId, on);
                        if (on) physics.setBodyVelocity(o.physId, chrono::ChVector3d(0, 0, 0), chrono::ChVector3d(0, 0, 0));
                        break;
                    }
                    case ctl::Quantity::MeshScale: {
                        // 三角メッシュの当たりの形の倍率（約束 v45）。密度を保つ（質量は倍率の 3 乗）。
                        // 同じ値は渡し直さない。0 以下は無視する。
                        if (!(v > 0.0)) break;
                        if (b.applied && b.lastApplied == v) break;
                        GameObject& o = scene.object(std::size_t(b.object));
                        if (!o.alive || o.physId == GameObject::kInvalidId) break;
                        if (physics.scaleTriangleMesh(o.physId, v, true)) o.meshScale = float(v);
                        b.applied = true;
                        b.lastApplied = v;
                        break;
                    }
                    default: break;
                }
                break;
            }
            case ctl::Source::Emitter:
                // 見た目だけ（パーティクルの量）。毎ステップ書く = ゼロ次ホールド。
                if (effects_) effects_->setRate(b.emitter, v);
                break;
            case ctl::Source::Audio:
                // 音を作るのは音声のスレッド。ここは指示を Scene へ渡すだけ（SceneAudio.cpp）。
                if (b.ref.quantity == ctl::Quantity::AudioPlay) {
                    // 0.5 をまたいだときだけ Play / Stop（毎ステップ鳴らし直さない）。
                    const double prev = b.applied ? b.lastApplied : 0.0;
                    if (prev <= 0.5 && v > 0.5) scene.audioPlay(b.audio, scene.physicsSimTime());
                    if (prev > 0.5 && v <= 0.5) scene.audioStop(b.audio);
                    b.applied = true;
                    b.lastApplied = v;
                } else if (b.ref.quantity == ctl::Quantity::AudioTrigger) {
                    // 立ち上がりで一発（下がっても止めない = PlayOneShot）。
                    const double prev = b.applied ? b.lastApplied : 0.0;
                    if (prev <= 0.5 && v > 0.5) scene.audioPlay(b.audio, scene.physicsSimTime());
                    b.applied = true;
                    b.lastApplied = v;
                } else if (b.ref.quantity == ctl::Quantity::AudioVolume && !b.audioGroup.empty()) {
                    // グループ: 文書の音量 × 出力（負は 0）。
                    for (const auto& [i, vol] : b.audioGroup) audioWrites_[i].volume = vol * std::max(0.0, v);
                } else if (b.ref.quantity == ctl::Quantity::AudioVolume) {
                    audioWrites_[b.audio].volume = v;
                } else if (b.ref.quantity == ctl::Quantity::AudioPitch) {
                    audioWrites_[b.audio].pitch = v;
                }
                break;
            case ctl::Source::Transmission:
                // 入力は保持（次に書くまで）。AT はこのステップの終わりに進む。
                if (std::size_t(b.trans) < trans_.size() && trans_[std::size_t(b.trans)].driveline) {
                    wizengine::transmission::atSetInput(
                        trans_[std::size_t(b.trans)].driveline->inputs(), b.transQty, v);
                }
                break;
            case ctl::Source::Var:
                // 表へすぐ書く = 後の制御器が同じステップで読む。置き場は覚えておく
                // （毎回名前で引かない。無ければここで足すのは vars_[名前] と同じ）。
                if (!(b.slot && b.slotEpoch == varsEpoch_)) {
                    b.slot = &vars_[b.ref.target];
                    b.slotEpoch = varsEpoch_;
                }
                *b.slot = v;
                break;
            case ctl::Source::Shm:
                // 共有メモリへすぐ書く（var: と同じ）。値が変わったときだけ = 外の読み手は
                // writes の数で「新しい値か」を見られる。NaN は書かない。
                if (shm_ && b.shm >= 0 && std::isfinite(v) && shm_->read(b.shm) != v) {
                    shm_->write(b.shm, v);
                }
                break;
            case ctl::Source::Scene: {
                if (!std::isfinite(v)) break;
                if (b.ref.target == "freeze") {
                    // scene:freeze: 0.5 をまたいだときだけ（最初の 1 回は今の値で）固定 / 戻す。
                    const bool on = v > 0.5;
                    if (!b.applied || (b.lastApplied > 0.5) != on) scene.freezeDynamicBodies(on);
                    b.applied = true;
                    b.lastApplied = v;
                    break;
                }
                const std::string& what = b.ref.target;
                if (what.compare(0, 7, "assert:") == 0 || what.compare(0, 6, "check:") == 0) {
                    // 検証: 偽になった瞬間（最初の評価で偽なら最初）に知らせる。assert は一時停止も。
                    const bool wasTrue = b.applied ? b.lastApplied > 0.5 : true;
                    if (wasTrue && !(v > 0.5)) {
                        const bool stops = what[0] == 'a';
                        AssertRecord& rec = asserts_[what];
                        rec.stops = stops;
                        rec.fails += 1;
                        rec.lastTime = scene.physicsSimTime();
                        LOGW("control", "%s failed at t = %.3f s (controller '%s')%s", what.c_str(),
                             rec.lastTime, rt.desc.formula.c_str(), stops ? " - pausing" : "");
                        char t[32];
                        std::snprintf(t, sizeof(t), "%.3f", rec.lastTime);
                        scene.editor().setStatus("検証 " + what + " が t = " + t + " s で偽になりました" +
                                                 (stops ? "（一時停止）" : ""));
                        if (stops) scene.postCommand(0, {{"cmd", "pause"}, {"paused", true}});
                        assertFailed_ = true;
                    }
                    b.applied = true;
                    b.lastApplied = v;
                    break;
                }
                // message: 立ち上がりでイベントの onMessage へ（このステップの物理の後に発火する）。
                // scene:reset: 立ち上がりで 1 回頼む（物理のループが次のパスの始めに Reset）。
                // xr:recenter: 立ち上がりで HMD の位置合わせを 1 回頼む（次に描くフレーム）。
                // scene:pause / scene:stop: 立ち上がりで一時停止 / エディタへ（無い起動は一時停止）。
                const double prev = b.applied ? b.lastApplied : 0.0;
                if (prev <= 0.5 && v > 0.5) {
                    if (what.compare(0, 8, "message:") == 0) {
                        scene.postMessage(what.substr(8));
                    } else if (what == "xr.recenter") {
                        scene.requestHmdRecenter();
                    } else if (what == "app.quit") {
                        scene.requestQuit();
                    } else if (what == "pause" || (what == "stop" && !scene.editorEnabled())) {
                        scene.postCommand(0, {{"cmd", "pause"}, {"paused", true}});
                    } else if (what == "stop") {
                        scene.postCommand(0, {{"cmd", "mode"}, {"mode", "editor"}});
                    } else {
                        scene.requestReset();
                    }
                }
                b.applied = true;
                b.lastApplied = v;
                break;
            }
            case ctl::Source::Key: break;  // センサだけ
            case ctl::Source::Drive: break;
            case ctl::Source::Ui: {
                // 値が変わったときだけ書く（setUiProp と同じ上書き。Reset・停止で消える）。
                if (b.uiCanvas < 0 || b.uiProp < 0 || !std::isfinite(v)) break;
                const double w = b.uiBool ? (v > 0.5 ? 1.0 : 0.0) : v;
                if (b.applied && b.lastApplied == w) break;
                b.applied = true;
                b.lastApplied = w;
                scene.ui().setNodeProp(b.uiCanvas, b.uiElement, -1,
                                       static_cast<wizengine::ui::Prop>(b.uiProp),
                                       wizengine::ui::numberValue(w));
                break;
            }
            case ctl::Source::Table:
                if (b.tableCol == kTableOpen) {
                    // 立ち上がりで 1 回、CSV を選ぶダイアログを頼む（開くのは main のループ）。
                    if ((!b.applied || b.lastApplied <= 0.5) && v > 0.5) {
                        scene.requestTableDialog(b.ref.target);
                    }
                    b.applied = true;
                    b.lastApplied = v;
                    break;
                }
                // 再生時刻。すぐ入れる = 後の制御器が同じステップで読む（var: と同じ）。
                if (std::size_t(b.table) < tables_.size()) {
                    tables_[std::size_t(b.table)].playTime = v;
                    tables_[std::size_t(b.table)].written = true;
                }
                break;
            case ctl::Source::Air: {
                // ステップの終わりにまとめて Scene へ（後の制御器が勝つ）。範囲は
                // resolveAir が丸める。
                wizengine::fluid::AirOverride::Field f;
                if (airField(b.ref.sub, f)) airWrites_.set(f, v);
                break;
            }
            case ctl::Source::Gravity: {
                // ステップの終わりにまとめて Scene へ（後の制御器が勝つ）。
                const int gi = gravityIndex(b.ref.sub);
                if (gi >= 0 && std::isfinite(v)) gravityWrites_[gi] = v;
                break;
            }
            case ctl::Source::Contact: {
                // 0.5 をまたいだときだけ切り替える（最初は当たる状態 = 切るときだけ効く）。
                const bool on = v > 0.5;
                const bool was = b.applied ? b.lastApplied > 0.5 : true;
                b.applied = true;
                b.lastApplied = v;
                if (was == on) break;
                const std::size_t pa = scene.bodyPhysId(b.object);   // -1 = 地面
                const std::size_t pb = scene.bodyPhysId(b.object2);
                physics.setPairContactEnabled(pa, pb, on);
                break;
            }
            case ctl::Source::Ray: {
                // すぐ入れる（var: と同じ = 後の制御器が同じステップで新しい線分の当たりを読む）。
                if (!std::isfinite(v)) break;
                RayState& s = rays_[b.ref.target];
                const std::string& q = b.ref.sub;
                double* slot = q == "ox" ? &s.o[0] : q == "oy" ? &s.o[1] : q == "oz" ? &s.o[2]
                             : q == "dx" ? &s.d[0] : q == "dy" ? &s.d[1] : q == "dz" ? &s.d[2]
                             : q == "len" ? &s.len : nullptr;
                if (slot) s.written = true;
                if (slot && *slot != v) {
                    *slot = v;
                    s.cast = false;
                }
                break;
            }
            case ctl::Source::Param:
                // 値が変わったときだけ書く（同じ値を出し続けている間はスライダーで
                // 上書きできる）。後の制御器が同じステップで読めるよう写しにも入れる。
                if (b.applied && b.lastApplied == v) break;
                b.applied = true;
                b.lastApplied = v;
                params_[b.ref.target] = v;
                paramWrites_[b.ref.target] = v;
                break;
            case ctl::Source::Vehicle: {
                Drive& d = slotFor(drives, b.object);
                switch (b.ref.quantity) {
                    case ctl::Quantity::Throttle:
                        d.mask |= VehicleComponent::kDriveThrottle;
                        d.in.throttle = std::max(0.0, std::min(1.0, v));
                        break;
                    case ctl::Quantity::Brake:
                        d.mask |= VehicleComponent::kDriveBrake;
                        d.in.brake = std::max(0.0, std::min(1.0, v));
                        break;
                    case ctl::Quantity::Steer:
                        d.mask |= VehicleComponent::kDriveSteer;
                        d.in.steer = std::max(-1.0, std::min(1.0, v));
                        break;
                    case ctl::Quantity::Handbrake:
                        d.mask |= VehicleComponent::kDriveHandbrake;
                        d.in.handbrake = std::max(0.0, std::min(1.0, v));
                        break;
                    default: break;
                }
                break;
            }
            default: break;
        }
    }
    for (const auto& kv : loads) {
        const GameObject& o = scene.object(std::size_t(kv.first));
        if (!o.alive || o.physId == GameObject::kInvalidId) continue;
        const Load& l = kv.second;
        if (ctl::length(l.force) > 0.0) physics.applyForce(o.physId, toChrono(l.force), dt);
        if (ctl::length(l.torque) > 0.0) {
            // トルクの口は無いので、重心の両側に逆向きの力を掛ける（合力 0）。
            const ctl::BodyState s = bodyState(scene, kv.first);
            ctl::Vec3 offset, f;
            ctl::torqueAsCouple(l.torque, 0.5, offset, f);
            physics.applyForceAtPoint(o.physId, toChrono(f), toChrono(s.p + offset), dt);
            physics.applyForceAtPoint(o.physId, toChrono(f * -1.0), toChrono(s.p - offset), dt);
        }
    }
    for (const auto& kv : velWrites) {
        const GameObject& o = scene.object(std::size_t(kv.first));
        if (!o.alive || o.physId == GameObject::kInvalidId) continue;
        const chrono::ChVector3d lin0 = physics.bodyVelocity(o.physId);
        const chrono::ChVector3d ang0 = physics.bodyAngularVelocity(o.physId);
        const VelWrite& w = kv.second;
        const double cur[6] = {lin0.x(), lin0.y(), lin0.z(), ang0.x(), ang0.y(), ang0.z()};
        double nv[6];
        for (int k = 0; k < 6; ++k) nv[k] = w.has[k] ? w.v[k] : cur[k];
        physics.setBodyVelocity(o.physId, chrono::ChVector3d(nv[0], nv[1], nv[2]),
                                chrono::ChVector3d(nv[3], nv[4], nv[5]));
    }
    if (vehicles_) {
        for (const auto& kv : drives) {
            vehicles_->setControlDrive(std::size_t(kv.first), kv.second.mask, kv.second.in);
        }
    }
}

// ---- AT ------------------------------------------------------------------------
void ControlComponent::rebuildTransmissions(Scene& scene) {
    namespace at = wizengine::transmission;
    PhysicsWorld& physics = scene.physics();
    // 前の網は外す（系を作り直した後なら一覧はもう空 = 何もしない）。
    physics.removeAllShaftNetworks();
    trans_.clear();
    transSerial_ = physics.systemSerial();
    for (const auto& d : scene.editor().transmissions()) {
        TransRuntime t;
        t.name = d.name;
        t.driveline = std::make_unique<AtDriveline>(d);
        const at::AtKinematics& kin = t.driveline->kinematics();
        for (const auto& e : kin.errors()) {
            LOGW("control", "transmission '%s': %s", d.name.c_str(), e.c_str());
        }
        for (const auto& w : kin.warnings()) {
            LOGI("control", "transmission '%s': %s", d.name.c_str(), w.c_str());
        }
        if (!kin.ok()) {
            t.error = kin.errors().empty() ? "invalid transmission" : kin.errors().front();
            trans_.push_back(std::move(t));
            continue;
        }
        // つなぐ剛体（名前で引く）。向きはワールドで書かれているので、今の姿勢で剛体の
        // ローカルへ直す（シミュレート開始時 = 置いた姿勢）。エンジン軸の初めの回転は
        // input = body なら剛体の今の回転。
        AtDriveline::Bodies links;
        double w0 = d.engine.idle * wizengine::kPi / 30.0;
        if (d.input != at::InputMode::Torque) w0 = 0.0;
        auto find = [&](const std::string& name, ctl::BodyState* state) {
            if (name.empty()) return AtDriveline::Bodies::kNone;
            for (std::size_t i = 0; i < scene.objectCount(); ++i) {
                const GameObject& o = scene.object(i);
                if (!o.alive || o.desc.name != name || o.physId == GameObject::kInvalidId) continue;
                t.linked.emplace_back(int(i), o.physId);
                if (state) *state = bodyState(scene, int(i));
                return o.physId;
            }
            return AtDriveline::Bodies::kNone;
        };
        auto toLocal = [](const ctl::BodyState& bs, const double w[3], double out[3]) {
            const ctl::Vec3 l = ctl::rotate(ctl::conj(bs.q), ctl::Vec3{w[0], w[1], w[2]});
            out[0] = l.x;
            out[1] = l.y;
            out[2] = l.z;
        };
        if (d.input == at::InputMode::Body) {
            ctl::BodyState bs;
            links.engine = find(d.engine.body, &bs);
            if (links.engine != AtDriveline::Bodies::kNone) {
                toLocal(bs, d.engine.axis, links.engineAxis);
                w0 = bs.w.x * d.engine.axis[0] + bs.w.y * d.engine.axis[1] +
                     bs.w.z * d.engine.axis[2];
            }
        }
        {
            ctl::BodyState bs;
            links.caseBody = find(d.output.caseBody, &bs);
            if (links.caseBody != AtDriveline::Bodies::kNone) {
                toLocal(bs, d.engine.axis, links.caseLong);
                toLocal(bs, d.output.axle, links.caseLat);
            }
        }
        if (d.load == at::LoadMode::Axle) {
            ctl::BodyState bs;
            links.left = find(d.output.leftWheel, &bs);
            if (links.left != AtDriveline::Bodies::kNone) toLocal(bs, d.output.axle, links.leftAxis);
            links.right = find(d.output.rightWheel, &bs);
            if (links.right != AtDriveline::Bodies::kNone) toLocal(bs, d.output.axle, links.rightAxis);
        }
        std::string err;
        t.running = t.driveline->build(physics, links, w0, err);
        if (!t.running) {
            t.error = err;
            LOGW("control", "transmission '%s': %s", d.name.c_str(), err.c_str());
        } else {
            std::string ratios;
            const auto& gears = kin.gears();
            for (std::size_t g = 0; g < gears.size(); ++g) {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%s%s %.3f", ratios.empty() ? "" : ", ",
                              d.gears[g].name.c_str(), gears[g].ratio);
                ratios += buf;
            }
            LOGI("control", "transmission '%s': Chrono shaft network, input=%s load=%s, %zu gears "
                            "(%s)",
                 d.name.c_str(), at::inputModeName(d.input), at::loadModeName(d.load),
                 gears.size(), ratios.c_str());
            // Chrono のトルコンとねじりばねは陽的な力なので刻みが粗いと発散し、APGD は
            // シャフトのクラッチ（箱型の拘束）を解けない（AtDriveline の確認で 120 Hz・
            // APGD とも発散、200 Hz 以上の bb / psor で安定）。
            const double hz = scene.physicsHz() * std::max(1, scene.substeps());
            if (hz < 199.0) {
                LOGW("control", "transmission '%s': the physics runs at %.0f Hz - the shaft "
                                "network needs 200 Hz or more (raise <option rate> or substeps)",
                     d.name.c_str(), hz);
            }
            const std::string& solver = physics.solverName();
            if (solver == "apgd" || solver == "jacobi") {
                LOGW("control", "transmission '%s': solver '%s' does not handle the shaft "
                                "clutches well - use bb or psor",
                     d.name.c_str(), solver.c_str());
            }
        }
        trans_.push_back(std::move(t));
    }
}

bool ControlComponent::transmissionsStale(Scene& scene) const {
    if (trans_.empty()) return false;
    if (scene.physics().systemSerial() != transSerial_) return true;
    for (const auto& t : trans_) {
        for (const auto& l : t.linked) {
            if (std::size_t(l.first) >= scene.objectCount()) return true;
            const GameObject& o = scene.object(std::size_t(l.first));
            if (!o.alive || o.physId != l.second) return true;
        }
    }
    return false;
}

void ControlComponent::applyTransmissions(Scene& scene, double dt) {
    for (auto& t : trans_) {
        if (t.running) t.driveline->apply(scene.physics(), dt);
    }
}

// ---- HTTP ---------------------------------------------------------------------
void ControlComponent::publishStatus() {
    nlohmann::json list = nlohmann::json::array();
    for (const Runtime& rt : runtimes_) {
        nlohmann::json c;
        c["formula"] = rt.desc.formula;
        c["period"] = rt.desc.period;
        c["enabled"] = rt.desc.enabled;
        c["ok"] = rt.instance != nullptr;
        c["backend"] = rt.instance ? rt.instance->backend() : "";
        c["inputs"] = rt.inNames;
        // 出力が多い制御器は頭の kStatusMaxOutputs 個だけ（数は outputCount）
        const std::size_t nOut = std::min(rt.outNames.size(), kStatusMaxOutputs);
        c["outputCount"] = rt.outNames.size();
        if (nOut == rt.outNames.size()) {
            c["outputs"] = rt.outNames;
        } else {
            c["outputs"] = std::vector<std::string>(rt.outNames.begin(), rt.outNames.begin() + std::ptrdiff_t(nOut));
        }
        c["errors"] = rt.errors;
        c["warnings"] = rt.warnings;
        c["execs"] = rt.execs;
        c["failures"] = rt.failures;
        c["last"] = nlohmann::json::array();
        for (std::size_t i = 0; i < rt.outVals.size() && i < kStatusMaxOutputs; ++i) {
            const double v = rt.outVals[i];
            c["last"].push_back(std::isfinite(v) ? v : 0.0);
        }
        list.push_back(std::move(c));
    }
    nlohmann::json vars = nlohmann::json::object();
    for (const auto& kv : vars_) vars[kv.first] = std::isfinite(kv.second) ? kv.second : 0.0;
    // 共有メモリのチャンネル（今の値。外のプログラムが作ったものも含む）。
    nlohmann::json shmChannels = nlohmann::json::object();
    if (shm_) {
        for (const auto& c : shm_->channels()) {
            shmChannels[c.name] = std::isfinite(c.value) ? c.value : 0.0;
        }
    }
    nlohmann::json trans = nlohmann::json::array();
    for (const auto& t : trans_) {
        nlohmann::json e;
        e["name"] = t.name;
        e["ok"] = t.running;
        e["error"] = t.error;
        if (t.running) {
            const auto& tm = t.driveline->readout();
            auto fin = [](double v) { return std::isfinite(v) ? v : 0.0; };
            e["gear"] = tm.gear;
            e["targetGear"] = tm.targetGear;
            e["shifting"] = tm.shifting;
            e["engineRpm"] = fin(tm.engineRpm);
            e["outputRpm"] = fin(tm.outputRpm);
            e["speedKmh"] = fin(tm.speed * 3.6);
            e["lockup"] = fin(tm.lockup);
            e["outputTorque"] = fin(tm.outputTorque);
        }
        trans.push_back(std::move(e));
    }
    nlohmann::json tables = nlohmann::json::array();
    for (const auto& t : tables_) {
        nlohmann::json e;
        e["name"] = t.desc.name;
        e["file"] = t.desc.file;
        e["rows"] = t.data.rows();
        e["duration"] = t.data.duration();
        e["rate"] = t.data.rate();
        e["columns"] = t.data.columns();
        e["error"] = t.error;
        e["warnings"] = t.warnings;
        e["time"] = std::isfinite(t.playTime) ? t.playTime : 0.0;
        tables.push_back(std::move(e));
    }
    std::lock_guard<std::mutex> lk(mutex_);
    status_ = nlohmann::json::object();
    status_["running"] = !runtimes_.empty();
    status_["controllers"] = std::move(list);
    status_["vars"] = std::move(vars);
    status_["shm"] = std::move(shmChannels);
    status_["transmissions"] = std::move(trans);
    status_["tables"] = std::move(tables);
    nlohmann::json asserts = nlohmann::json::array();
    for (const auto& kv : asserts_) {
        asserts.push_back({{"name", kv.first}, {"stops", kv.second.stops}, {"fails", kv.second.fails},
                           {"time", kv.second.lastTime}});
    }
    status_["asserts"] = std::move(asserts);
}

void ControlComponent::swapInstance(Runtime& rt, std::unique_ptr<fml::FormulaInstance> next) {
    if (!next) return;
    const int n = rt.program ? rt.program->stateCount() : 0;
    double* src = rt.instance ? rt.instance->stateData() : nullptr;
    double* dst = next->stateData();
    if (src && dst) {
        for (int i = 0; i < n; ++i) dst[i] = src[i];
    }
    rt.instance = std::move(next);
}

void ControlComponent::onPhysicsPassEnd(Scene&) {
    for (auto& rt : runtimes_) {
        if (!rt.probeDirty) continue;
        rt.probeDirty = false;
        publishProbe(rt);
    }
}

void ControlComponent::publishProbe(Runtime& rt) {
    const double* slots = rt.instance ? rt.instance->slotData() : nullptr;
    if (!slots || !rt.program) return;
    nlohmann::json values = nlohmann::json::object();
    for (const fml::FormulaInstr& k : rt.program->instructions()) {
        double v = 0.0;
        if (k.op == fml::FormulaOp::Out) {
            v = k.in[0] >= 0 ? slots[k.in[0]] : 0.0;
        } else if (k.out[0] >= 0) {
            v = slots[k.out[0]];
        } else {
            continue;  // 状態の取り込み（命令列の最後）は値を持たない
        }
        const std::string key = std::to_string(k.nodeId);
        if (std::isfinite(v)) {
            values[key] = v;
        } else {
            values[key] = nullptr;
        }
    }
    nlohmann::json j;
    j["formula"] = rt.desc.formula;
    j["time"] = rt.probeTime;
    j["execs"] = rt.execs;
    j["values"] = std::move(values);
    std::string text = wizengine::jsonDumpLenient(j);
    std::lock_guard<std::mutex> lk(mutex_);
    probeValues_[rt.desc.formula] = std::move(text);
}

std::string ControlComponent::probeJson(const std::string& formula) {
    std::lock_guard<std::mutex> lk(mutex_);
    // 記録に上限（片付けはシミュレート中の経路にしか無く、口は誰でも叩ける）。
    if (probeWanted_.size() < 64 || probeWanted_.count(formula)) {
        probeWanted_[formula] = std::chrono::steady_clock::now();
    }
    const auto it = probeValues_.find(formula);
    if (it != probeValues_.end()) return it->second;
    nlohmann::json j;
    j["formula"] = formula;
    j["values"] = nlohmann::json::object();
    return wizengine::jsonDumpLenient(j);
}

bool ControlComponent::readsHeldKey(const std::string& name) const {
    const std::string signal = "key:" + name + ".down";
    std::lock_guard<std::mutex> lk(mutex_);
    const auto list = status_.find("controllers");
    if (list == status_.end()) return false;
    for (const auto& c : *list) {
        if (!c["enabled"].get<bool>() || !c["ok"].get<bool>()) continue;
        const auto& inputs = c["inputs"];
        if (std::find(inputs.begin(), inputs.end(), signal) != inputs.end()) return true;
    }
    return false;
}

nlohmann::json ControlComponent::statusJson() const {
    std::lock_guard<std::mutex> lk(mutex_);
    nlohmann::json j = status_;
    j["run"] = run_;
    j["seq"] = seq_;
    return j;
}

std::string ControlComponent::samplesJson(std::uint64_t since, std::size_t maxRows) const {
    std::lock_guard<std::mutex> lk(mutex_);
    nlohmann::json j;
    j["run"] = run_;
    // since が未来（サーバーを再起動した等）なら最初から送る。
    if (since > seq_) since = 0;
    // seq の小さい順に最大 maxRows 行（複数の制御器の行を通し番号で混ぜる）。
    // 送った最後の番号を seq に返す = 次はそこから。
    std::vector<std::size_t> pos(series_.size(), 0);
    for (std::size_t s = 0; s < series_.size(); ++s) {
        const auto& rows = series_[s].rows;
        pos[s] = std::size_t(std::upper_bound(rows.begin(), rows.end(), since,
                                              [](std::uint64_t v, const auto& row) {
                                                  return v < row.first;
                                              }) -
                             rows.begin());
    }
    std::vector<nlohmann::json> out(series_.size(), nlohmann::json::array());
    std::uint64_t last = since;
    for (std::size_t n = 0; n < maxRows; ++n) {
        std::size_t best = series_.size();
        for (std::size_t s = 0; s < series_.size(); ++s) {
            if (pos[s] >= series_[s].rows.size()) continue;
            if (best == series_.size() ||
                series_[s].rows[pos[s]].first < series_[best].rows[pos[best]].first) {
                best = s;
            }
        }
        if (best == series_.size()) break;
        const auto& row = series_[best].rows[pos[best]++];
        nlohmann::json r = nlohmann::json::array();
        for (double v : row.second) r.push_back(std::isfinite(v) ? v : 0.0);
        out[best].push_back(std::move(r));
        last = row.first;
    }
    j["seq"] = last;
    j["series"] = nlohmann::json::array();
    for (std::size_t s = 0; s < series_.size(); ++s) {
        nlohmann::json e;
        e["formula"] = series_[s].formula;
        e["names"] = series_[s].names;
        e["rows"] = std::move(out[s]);
        j["series"].push_back(std::move(e));
    }
    return wizengine::jsonDumpLenient(j);
}

std::vector<ControlComponent::RowChunk> ControlComponent::rowsSince(std::uint64_t& since) const {
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<RowChunk> out;
    std::uint64_t last = since;
    for (const Series& s : series_) {
        RowChunk c;
        c.formula = s.formula;
        c.names = s.names;
        for (const auto& row : s.rows) {
            if (row.first <= since) continue;
            c.rows.push_back(row.second);
            if (row.first > last) last = row.first;
        }
        out.push_back(std::move(c));
    }
    since = last;
    return out;
}

long ControlComponent::assertFailures() const {
    long n = 0;
    for (const auto& kv : asserts_) n += kv.second.fails;
    return n;
}

std::string ControlComponent::samplesCsv(const std::string& formula) const {
    std::lock_guard<std::mutex> lk(mutex_);
    const Series* s = nullptr;
    for (const auto& c : series_) {
        if (formula.empty() || c.formula == formula) {
            s = &c;
            break;
        }
    }
    if (!s) return "";
    std::string out = "time";
    for (const auto& n : s->names) out += "," + n;
    out += "\n";
    char buf[48];
    for (const auto& row : s->rows) {
        for (std::size_t i = 0; i < row.second.size(); ++i) {
            std::snprintf(buf, sizeof(buf), "%s%.9g", i ? "," : "", row.second[i]);
            out += buf;
        }
        out += "\n";
    }
    return out;
}
