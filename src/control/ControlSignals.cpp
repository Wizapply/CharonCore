#include "control/ControlSignals.h"

#include "core/KeyName.h"
#include "core/PadState.h"
#include "core/SafeName.h"
#include "transmission/AtSignals.h"

#include <algorithm>
#include <utility>

namespace wizengine {
namespace control {

namespace {

struct Entry {
    const char* name;
    Quantity q;
};

const std::vector<Entry>& bodySensors() {
    static const std::vector<Entry> t = {
        {"x", Quantity::X},     {"y", Quantity::Y},         {"z", Quantity::Z},
        {"vx", Quantity::Vx},   {"vy", Quantity::Vy},       {"vz", Quantity::Vz},
        {"wx", Quantity::Wx},   {"wy", Quantity::Wy},       {"wz", Quantity::Wz},
        {"rx", Quantity::Rx},   {"ry", Quantity::Ry},       {"rz", Quantity::Rz},
        {"qw", Quantity::Qw},   {"qx", Quantity::Qx},       {"qy", Quantity::Qy},
        {"qz", Quantity::Qz},
        {"speed", Quantity::Speed}, {"vfwd", Quantity::VFwd}, {"vlat", Quantity::VLat},
    };
    return t;
}
const std::vector<Entry>& jointSensors() {
    static const std::vector<Entry> t = {
        {"angle", Quantity::Angle}, {"rate", Quantity::Rate},   {"pos", Quantity::Pos},
        {"vel", Quantity::Vel},     {"force", Quantity::Force}, {"torque", Quantity::Torque},
    };
    return t;
}
const std::vector<Entry>& vehicleSensors() {
    static const std::vector<Entry> t = {
        {"speed", Quantity::VehSpeed}, {"rpm", Quantity::Rpm}, {"gear", Quantity::Gear},
    };
    return t;
}
const std::vector<Entry>& bodyActuators() {
    static const std::vector<Entry> t = {
        {"fx", Quantity::Fx},   {"fy", Quantity::Fy},   {"fz", Quantity::Fz},
        {"tx", Quantity::Tx},   {"ty", Quantity::Ty},   {"tz", Quantity::Tz},
        {"lfx", Quantity::LFx}, {"lfy", Quantity::LFy}, {"lfz", Quantity::LFz},
        {"ltx", Quantity::LTx}, {"lty", Quantity::LTy}, {"ltz", Quantity::LTz},
        {"vx", Quantity::Vx},   {"vy", Quantity::Vy},   {"vz", Quantity::Vz},
        {"wx", Quantity::Wx},   {"wy", Quantity::Wy},   {"wz", Quantity::Wz},
        {"enabled", Quantity::Enabled},
        {"meshscale", Quantity::MeshScale},
        {"kinematic", Quantity::Kinematic},
    };
    return t;
}
const std::vector<Entry>& jointActuators() {
    static const std::vector<Entry> t = {{"target", Quantity::Target}, {"enabled", Quantity::Enabled}};
    return t;
}
const std::vector<Entry>& shaftSensors() {
    static const std::vector<Entry> t = {{"w", Quantity::ShaftW}, {"angle", Quantity::ShaftAngle}};
    return t;
}
const std::vector<Entry>& shaftActuators() {
    static const std::vector<Entry> t = {
        {"ratio", Quantity::ShaftRatio}, {"torque", Quantity::ShaftTorque}, {"throttle", Quantity::ShaftThrottle}};
    return t;
}
const std::vector<Entry>& emitterActuators() {
    static const std::vector<Entry> t = {{"rate", Quantity::EmitRate}};
    return t;
}
const std::vector<Entry>& audioActuators() {
    static const std::vector<Entry> t = {{"play", Quantity::AudioPlay},
                                         {"trigger", Quantity::AudioTrigger},
                                         {"volume", Quantity::AudioVolume},
                                         {"pitch", Quantity::AudioPitch}};
    return t;
}
const std::vector<Entry>& vehicleActuators() {
    static const std::vector<Entry> t = {
        {"throttle", Quantity::Throttle}, {"brake", Quantity::Brake},
        {"steer", Quantity::Steer},       {"handbrake", Quantity::Handbrake},
    };
    return t;
}

// air: の量（読める量。書ける量は local_pressure を除いたもの）。
const std::vector<std::string>& airSensorNames() {
    static const std::vector<std::string> t = {
        "density", "temperature", "humidity", "pressure", "local_pressure", "altitude",
        "wind_x",  "wind_y",      "wind_z",   "drag",     "lift",           "magnus",
    };
    return t;
}
const std::vector<std::string>& airActuatorNames() {
    static const std::vector<std::string> t = [] {
        std::vector<std::string> v;
        for (const auto& n : airSensorNames()) {
            if (n != "local_pressure") v.push_back(n);
        }
        return v;
    }();
    return t;
}

// gravity: の量（読む・書く とも同じ）。
const std::vector<std::string>& gravityNames() {
    static const std::vector<std::string> t = {"cx", "cy", "cz", "strength"};
    return t;
}

// ray: の量（読む = 当たりの結果、書く = 線分の始点・向き・長さ）。
const std::vector<std::string>& raySensorNames() {
    static const std::vector<std::string> t = {"hit", "dist", "px", "py", "pz", "nx", "ny", "nz"};
    return t;
}
const std::vector<std::string>& rayActuatorNames() {
    static const std::vector<std::string> t = {"ox", "oy", "oz", "dx", "dy", "dz", "len"};
    return t;
}

// view: と hand: の量（読むだけ）。
const std::vector<Entry>& viewSensors() {
    static const std::vector<Entry> t = {
        {"x", Quantity::X},   {"y", Quantity::Y},   {"z", Quantity::Z},   {"qw", Quantity::Qw},
        {"qx", Quantity::Qx}, {"qy", Quantity::Qy}, {"qz", Quantity::Qz}, {"hmd", Quantity::Hmd},
    };
    return t;
}
const std::vector<Entry>& handSensors() {
    static const std::vector<Entry> t = {
        {"tracked", Quantity::Tracked},
        {"x", Quantity::X},   {"y", Quantity::Y},   {"z", Quantity::Z},
        {"qw", Quantity::Qw}, {"qx", Quantity::Qx}, {"qy", Quantity::Qy}, {"qz", Quantity::Qz},
        {"vx", Quantity::Vx}, {"vy", Quantity::Vy}, {"vz", Quantity::Vz},

    };
    return t;
}

// "kind:target.qty" を 3 つに分ける。kind だけ（"time"）は qty も target も空。
bool split(const std::string& name, std::string& kind, std::string& target,
           std::string& qty) {
    const std::size_t colon = name.find(':');
    if (colon == std::string::npos) {
        kind = name;
        target.clear();
        qty.clear();
        return true;
    }
    kind = name.substr(0, colon);
    const std::string rest = name.substr(colon + 1);
    const std::size_t dot = rest.rfind('.');
    if (dot == std::string::npos) {
        target = rest;
        qty.clear();
        return true;
    }
    target = rest.substr(0, dot);
    qty = rest.substr(dot + 1);
    return true;
}

bool lookup(const std::vector<Entry>& table, const std::string& qty, Quantity& out) {
    for (const Entry& e : table) {
        if (qty == e.name) {
            out = e.q;
            return true;
        }
    }
    return false;
}

std::string listOf(const std::vector<Entry>& table) {
    std::string s;
    for (const Entry& e : table) s += (s.empty() ? "" : " ") + std::string(e.name);
    return s;
}

bool parseWith(const std::string& name, bool sensor, SignalRef& out, std::string& error) {
    std::string kind, target, qty;
    split(name, kind, target, qty);
    if (sensor && kind == "time" && target.empty()) {
        out = SignalRef{Source::Time, "", Quantity::None, ""};
        return true;
    }
    if (kind == "shm") {
        // 共有メモリのチャンネル。名前は . や : や / を含んでよいので split せずにそのまま。
        // 文字の約束（shm::validChannelName）は bind が確かめる（ここは文書層を軽く保つ）。
        const std::string cname = name.substr(name.find(':') + 1);
        if (cname.empty()) {
            error = "\"" + name + "\": shm needs a channel name (shm:<name>)";
            return false;
        }
        out = SignalRef{Source::Shm, cname, Quantity::None, ""};
        return true;
    }
    if (sensor && kind == "drive") {
        const std::string q = name.substr(name.find(':') + 1);
        if (q != "throttle" && q != "brake" && q != "steer" && q != "handbrake") {
            error = "\"" + name + "\": unknown drive input (drive:throttle, drive:brake, "
                    "drive:steer, drive:handbrake)";
            return false;
        }
        out = SignalRef{Source::Drive, "", Quantity::None, q};
        return true;
    }
    if (sensor && (kind == "key" || kind == "ui" || (kind.compare(0, 3, "pad") == 0 && kind.size() <= 4))) {
        // 入力はイベントが受けて変数で送る（以前の key: / pad: / ui:….clicks の代わり）。
        error = "\"" + name + "\": formulas do not read input - send it from an event (" +
                (kind == "key" ? "onKey" : kind == "ui" ? "onUiClick" : "onPad") + " -> setVar) and read var:<name>";
        return false;
    }
    if (kind == "ui") {
        // ui:<Canvas>:<要素>.<性質>。名前（英数字と _ -）は . を含まないので、最後の . の後が性質。
        // 性質の種類（数 / 真偽）と Canvas・要素があるかは制御器を組むとき（ControlComponent）。
        const std::string rest = name.substr(name.find(':') + 1);
        const std::size_t dot = rest.rfind('.');
        const std::size_t colon = rest.find(':');
        if (dot == std::string::npos || colon == std::string::npos || colon == 0 ||
            colon + 1 >= dot || dot + 1 >= rest.size() ||
            rest.find(':', colon + 1) != std::string::npos) {
            error = "\"" + name + "\": needs ui:<canvas>:<element>.<property> (visible alpha enabled ...)";
            return false;
        }
        out = SignalRef{Source::Ui, rest.substr(0, dot), Quantity::None, rest.substr(dot + 1)};
        return true;
    }
    if (!sensor && kind == "app") {
        // アプリへの頼みごと。いまは終了だけ（scene: と同じく Source::Scene で運ぶ）。
        if (name.substr(name.find(':') + 1) != "quit") {
            error = "\"" + name + "\": unknown app actuator (app:quit)";
            return false;
        }
        out = SignalRef{Source::Scene, "app.quit", Quantity::None, ""};
        return true;
    }
    if (!sensor && kind == "scene") {
        const std::string what = name.substr(name.find(':') + 1);
        if (what != "reset" && what != "freeze" && what != "pause" && what != "stop") {
            error = "\"" + name + "\": unknown scene actuator (scene:reset, scene:freeze, scene:pause, scene:stop)";
            return false;
        }
        out = SignalRef{Source::Scene, what, Quantity::None, ""};
        return true;
    }
    if (!sensor && (kind == "assert" || kind == "check")) {
        // 検証: 真（0.5 より大きい）であるべき条件。偽になった瞬間に知らせる（assert は一時停止も）。
        // scene: と同じく Source::Scene で運ぶ（target = "assert:名前"）。
        const std::string what = name.substr(name.find(':') + 1);
        if (what.empty()) {
            error = "\"" + name + "\": needs a label (" + kind + ":<label>)";
            return false;
        }
        out = SignalRef{Source::Scene, kind + ":" + what, Quantity::None, ""};
        return true;
    }
    if (!sensor && kind == "xr") {
        // XR の HMD への頼みごと。いまは位置合わせだけ（scene: と同じく Source::Scene で運ぶ）。
        const std::string what = name.substr(name.find(':') + 1);
        if (what != "recenter") {
            error = "\"" + name + "\": unknown xr actuator (xr:recenter)";
            return false;
        }
        out = SignalRef{Source::Scene, "xr.recenter", Quantity::None, ""};
        return true;
    }
    if (!sensor && kind == "message") {
        // イベントの onMessage への合図（scene: と同じく Source::Scene で運ぶ。target = "message:名前"）。
        // 名前は onMessage の側の決まり（core/SafeName.h）に揃える = 違う字だと黙って届かない。
        const std::string what = name.substr(name.find(':') + 1);
        if (!isSafeName(what)) {
            error = "\"" + name + "\": needs message:<name> (letters, digits and _)";
            return false;
        }
        out = SignalRef{Source::Scene, "message:" + what, Quantity::None, ""};
        return true;
    }
    if (kind == "param" || kind == "var") {
        // パラメータ / 変数の名前は . を含まない（英数字と _ -）ので、そのまま使う。
        // どちらもセンサ（読む）とアクチュエータ（書く）の両方になれる。
        const std::string pname = name.substr(name.find(':') + 1);
        if (pname.empty()) {
            error = "\"" + name + "\": " + kind + " needs a name (" + kind + ":<name>)";
            return false;
        }
        out = SignalRef{kind == "param" ? Source::Param : Source::Var, pname, Quantity::None, ""};
        return true;
    }
    if (!sensor && kind == "scope") {
        // ラベルは . を含んでもよいので、split せずにそのまま使う。
        const std::string label = name.substr(name.find(':') + 1);
        if (label.empty()) {
            error = "\"" + name + "\": scope needs a label (scope:<label>)";
            return false;
        }
        out = SignalRef{Source::Scope, label, Quantity::None, ""};
        return true;
    }
    if (kind == "air") {
        // シーンに 1 つなので対象の名前は無い: air:<量>。
        const std::string qname = name.substr(name.find(':') + 1);
        const auto& list = sensor ? airSensorNames() : airActuatorNames();
        if (std::find(list.begin(), list.end(), qname) == list.end()) {
            std::string all;
            for (const auto& n : list) all += (all.empty() ? "" : " ") + n;
            error = "\"" + name + "\": unknown air " + (sensor ? "sensor" : "actuator") +
                    " quantity (air:<quantity> - " + all + ")";
            return false;
        }
        out = SignalRef{Source::Air, "", Quantity::Air, qname};
        return true;
    }
    if (kind == "gravity") {
        // シーンに 1 つなので対象の名前は無い: gravity:<量>。
        const std::string qname = name.substr(name.find(':') + 1);
        const auto& list = gravityNames();
        if (std::find(list.begin(), list.end(), qname) == list.end()) {
            error = "\"" + name + "\": unknown gravity quantity (gravity:<quantity> - cx cy cz strength)";
            return false;
        }
        out = SignalRef{Source::Gravity, "", Quantity::Gravity, qname};
        return true;
    }
    if (kind == "ray") {
        // 線分の名前は宣言しない（var: と同じく、最初に使った名前で生まれる）: ray:<名前>.<量>。
        const auto& list = sensor ? raySensorNames() : rayActuatorNames();
        if (target.empty() || std::find(list.begin(), list.end(), qty) == list.end()) {
            std::string all;
            for (const auto& n : list) all += (all.empty() ? "" : " ") + n;
            error = "\"" + name + "\": needs ray:<name>.<quantity> (" + all + ")";
            return false;
        }
        out = SignalRef{Source::Ray, target, Quantity::Ray, qty};
        return true;
    }
    if (kind == "contact") {
        // 2 体の名前を : で区切る（式の名前に使える文字は英数字・_・:・. だけ）: contact:<名前>:<名前>.enabled（world = 地面）。
        // センサは contact:<名前>:<名前>.touching（名前はオブジェクト・world・名前の頭が同じ物の組）。
        const char* want = sensor ? "touching" : "enabled";
        const std::size_t slash = target.find(':');
        if (slash == std::string::npos || slash == 0 || slash + 1 >= target.size() ||
            target.find(':', slash + 1) != std::string::npos || qty != want) {
            error = "\"" + name + "\": needs contact:<name>:<name>." + want + " (world = the ground)";
            return false;
        }
        out = SignalRef{Source::Contact, target, Quantity::Enabled, sensor ? "touching" : ""};
        return true;
    }
    if (kind == "trans") {
        // 量の名前は AT の中身（要素・軸の名前）で決まるので、ここでは形だけ見る。
        // 本当にあるかは制御器を組むとき（ControlComponent が transmission/AtSignals で引く）。
        if (target.empty() || qty.empty()) {
            error = "\"" + name + "\": needs trans:<name>.<quantity>";
            return false;
        }
        out = SignalRef{Source::Transmission, target, Quantity::Trans, qty};
        return true;
    }
    if (kind == "table") {
        // 列名は CSV の中身で決まるので、ここでは形だけ見る。本当にあるかは制御器を
        // 組むとき（ControlComponent が control/TableData で引く）。書けるのは time と open だけ。
        if (target.empty() || qty.empty()) {
            error = "\"" + name + "\": needs table:<name>.<column> (or .time / .duration / .changes)";
            return false;
        }
        if (!sensor && qty != "time" && qty != "open") {
            error = "\"" + name + "\": only table:<name>.time and table:<name>.open can be written";
            return false;
        }
        out = SignalRef{Source::Table, target, Quantity::Table, qty};
        return true;
    }
    if (kind == "audiogroup" && !sensor) {
        // 音源のグループ（<audiosource group>）の音量をまとめて。量は volume だけ。
        if (target.empty() || qty != "volume") {
            error = "\"" + name + "\": needs audiogroup:<group>.volume";
            return false;
        }
        out = SignalRef{Source::Audio, target, Quantity::AudioVolume, "group"};
        return true;
    }
    const std::vector<Entry>* table = nullptr;
    Source src = Source::Body;
    if (kind == "body") {
        src = Source::Body;
        table = sensor ? &bodySensors() : &bodyActuators();
    } else if (kind == "joint") {
        src = Source::Joint;
        table = sensor ? &jointSensors() : &jointActuators();
    } else if (kind == "vehicle") {
        src = Source::Vehicle;
        table = sensor ? &vehicleSensors() : &vehicleActuators();
    } else if (kind == "shaft") {
        src = Source::Shaft;
        table = sensor ? &shaftSensors() : &shaftActuators();
    } else if (kind == "view" && sensor) {
        src = Source::View;
        table = &viewSensors();
        int slot = -1;
        if (!viewSlot(target, slot)) {
            error = "\"" + name + "\": needs view:viewer.<quantity> or view:cam<N>.<quantity> (" +
                    listOf(*table) + ")";
            return false;
        }
    } else if (kind == "hand" && sensor) {
        src = Source::Hand;
        table = &handSensors();
        if (target != "left" && target != "right") {
            error = "\"" + name + "\": needs hand:left.<quantity> or hand:right.<quantity> (" +
                    listOf(*table) + ")";
            return false;
        }
        // x と y は X・Y ボタンの名前でもある。hand: では握りの位置なので、読める量を先に見る。
        Quantity pose = Quantity::None;
        if (!lookup(*table, qty, pose) &&
            (pad::indexOf(pad::handButtons(), qty) >= 0 || pad::indexOf(pad::handAxes(), qty) >= 0)) {
            error = "\"" + name + "\": formulas do not read input - send it from an event (onHand -> setVar) "
                    "and read var:<name>";
            return false;
        }
    } else if (kind == "emitter" && !sensor) {
        src = Source::Emitter;
        table = &emitterActuators();
    } else if (kind == "audio" && !sensor) {
        src = Source::Audio;
        table = &audioActuators();
    } else {
        error = "\"" + name + "\": unknown signal kind \"" + kind + "\" (" +
                (sensor ? "time, body:, joint:, vehicle:, shaft:, trans:, table:, air:, gravity:, ray:, view:, hand:, param:, var:, shm:, drive:"
                        : "body:, joint:, vehicle:, shaft:, trans:, table:, air:, gravity:, ray:, emitter:, audio:, audiogroup:, "
                          "contact:, ui:, param:, var:, shm:, scene:, xr:, message:, assert:, check:, scope:") +
                ")";
        return false;
    }
    if (target.empty()) {
        error = "\"" + name + "\": needs a name (" + kind + ":<name>.<quantity>)";
        return false;
    }
    Quantity q = Quantity::None;
    if (!lookup(*table, qty, q)) {
        error = "\"" + name + "\": unknown " + (sensor ? "sensor" : "actuator") +
                " quantity \"" + qty + "\" for " + kind + " (" + listOf(*table) + ")";
        return false;
    }
    out = SignalRef{src, target, q, ""};
    return true;
}

std::vector<std::string> names(const std::vector<Entry>& table) {
    std::vector<std::string> v;
    for (const Entry& e : table) v.emplace_back(e.name);
    return v;
}

}  // namespace

bool viewSlot(const std::string& target, int& slot) {
    slot = -1;
    if (target == "viewer") return true;
    // cam<番号>（<audiolistener camera> の保存形と同じ書き方）。
    if (target.size() < 4 || target.size() > 7 || target.compare(0, 3, "cam") != 0) return false;
    int n = 0;
    for (std::size_t i = 3; i < target.size(); ++i) {
        if (target[i] < '0' || target[i] > '9') return false;
        n = n * 10 + (target[i] - '0');
    }
    slot = n;
    return true;
}

bool parseSensor(const std::string& name, SignalRef& out, std::string& error) {
    return parseWith(name, true, out, error);
}

bool parseActuator(const std::string& name, SignalRef& out, std::string& error) {
    return parseWith(name, false, out, error);
}

const std::vector<std::string>& sensorQuantities(Source source) {
    // AT は要素・軸ごとの量を除いた共通の名前（唯一の定義は transmission/AtSignals）。
    if (source == Source::Transmission) return wizengine::transmission::atCommonSensorNames();
    if (source == Source::Air) return airSensorNames();
    if (source == Source::Gravity) return gravityNames();
    if (source == Source::Ray) return raySensorNames();
    if (source == Source::Contact) {
        static const std::vector<std::string> contact = {"touching"};
        return contact;
    }
    static const std::vector<std::string> body = names(bodySensors());
    static const std::vector<std::string> joint = names(jointSensors());
    static const std::vector<std::string> vehicle = names(vehicleSensors());
    static const std::vector<std::string> shaft = names(shaftSensors());
    static const std::vector<std::string> view = names(viewSensors());
    static const std::vector<std::string> hand = names(handSensors());
    static const std::vector<std::string> none;
    switch (source) {
        case Source::Body: return body;
        case Source::Joint: return joint;
        case Source::Vehicle: return vehicle;
        case Source::Shaft: return shaft;
        case Source::View: return view;
        case Source::Hand: return hand;
        default: return none;
    }
}

const std::vector<std::string>& actuatorQuantities(Source source) {
    if (source == Source::Transmission) return wizengine::transmission::atInputNames();
    if (source == Source::Air) return airActuatorNames();
    if (source == Source::Gravity) return gravityNames();
    if (source == Source::Ray) return rayActuatorNames();
    if (source == Source::Contact) {
        static const std::vector<std::string> contact = {"enabled"};
        return contact;
    }
    static const std::vector<std::string> body = names(bodyActuators());
    static const std::vector<std::string> joint = names(jointActuators());
    static const std::vector<std::string> vehicle = names(vehicleActuators());
    static const std::vector<std::string> shaft = names(shaftActuators());
    static const std::vector<std::string> emitter = names(emitterActuators());
    static const std::vector<std::string> audio = names(audioActuators());
    static const std::vector<std::string> none;
    switch (source) {
        case Source::Body: return body;
        case Source::Joint: return joint;
        case Source::Vehicle: return vehicle;
        case Source::Shaft: return shaft;
        case Source::Emitter: return emitter;
        case Source::Audio: return audio;
        default: return none;
    }
}

}  // namespace control
}  // namespace wizengine
