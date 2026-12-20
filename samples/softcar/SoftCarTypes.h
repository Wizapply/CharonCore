#pragma once

#include <cmath>

// ソフトボディ車（BeamNG 風のノード＆ビーム車両）の寸法と硬さ = 雛形の生成器
// （samples/softcar/gen_softcar）の入力。エンジンはこの型を知らない: 生成器が組んだ網を
// 汎用のノード＆ビーム構造（src/nodebeam/、assets/nodebeams/<名前>.xml）として書き出し、
// エンジンはそれを読むだけ（以前はエンジンに組み込みの <softcar> 節だった）。
//
// ---- 何を決めるか ------------------------------------------------------------
//   車全体は「ノード（質点）」と「ビーム（ばね + ダンパ + 塑性 + 破断）」の
//   網で、形・質量の配り方・剛性はこの値から SoftCarBuilder が組む（BeamNG の
//   jbeam を手で書く代わりに、寸法と硬さから生成する）。車輪もノードの輪
//   （トレッド 2 列 + ハブ 2 点）で、ハブはサスのアーム（ビーム）で車体に
//   つながる。だから衝突で車体がへこみ、アームが曲がればアライメントが狂い、
//   ちぎれれば車輪が外れる - どれも作り込んだ「壊れ方」ではなく網の結果。
//
// ---- 座標の約束（vehicle/VehicleTypes.h と同じ）---------------------------------
//   車体ローカル: 前 = -Z、右 = +X、上 = +Y。原点 = 車体の床の中心の真下にある
//   「地面の高さ」（<body pos> に置いた点が接地面になる = y = 0 に置けば
//   そのまま地面に立つ。車輪の半径とサスの沈みぶんはビルダーが合わせる）。
//   角度は度、それ以外は SI（m, kg, N, s, Pa）。
//
// ---- 値の増やし方 ----------------------------------------------------------
//   ここに属性を足したら SoftCarXml.h の書き出し / 読み込み、EditorTypes.h の
//   JSON（toJson / softCarFromJson）、samePhysics（見た目だけの値なら operator== のほう）を直す。読み込みは
//   必ず既定値付き（古い文書はそのまま読める）。
namespace wizengine {
namespace softcar {

enum class DriveKind { Rear, Front, All };

inline const char* driveName(DriveKind k) {
    switch (k) {
        case DriveKind::Front: return "fwd";
        case DriveKind::All: return "awd";
        default: return "rwd";
    }
}
inline bool driveFromName(const char* s, DriveKind& out) {
    const auto eq = [&](const char* t) {
        const char* a = s;
        const char* b = t;
        while (*a && *b && *a == *b) {
            ++a;
            ++b;
        }
        return *a == 0 && *b == 0;
    };
    if (eq("rwd")) out = DriveKind::Rear;
    else if (eq("fwd")) out = DriveKind::Front;
    else if (eq("awd")) out = DriveKind::All;
    else return false;
    return true;
}

struct SoftCarDesc {
    // ---- 車体の形（外形）----
    double length = 4.3;      // m（前後）
    double width = 1.75;      // m（左右）
    double height = 1.4;      // m（地面から屋根まで）
    double floor = 0.32;      // m（地面から床まで = 最低地上高の目安）
    double beltline = 0.9;    // m（地面からベルトライン = ボンネット / 窓の下端）
    double cabinFront = 0.42; // 屋根の前端（前端からの割合 0..1）
    double cabinRear = 0.82;  // 屋根の後端（前端からの割合 0..1）
    int sections = 12;        // 前後の断面の数（4..16。多いほど細かく潰れる）
    double bodyMass = 1150.0; // kg（車体のノードの合計。車輪は別）

    // ---- 車体の網 ----
    double stiffness = 1.2e6;    // N/m（ビーム 1 本の基準のばね定数。1 m あたりに直して長さで割る）
    double damping = 120.0;      // N·s/m（ビーム 1 本の減衰）
    double deform = 0.015;       // 塑性の始まるひずみ（伸び縮みの割合。これを超えた分は自然長が動く）
    double strength = 0.12;      // 破断のひずみ（これを超えたビームはちぎれる。0 = 切れない）
    double bodyFriction = 0.5;   // 車体のノードの摩擦係数（接地・壁）

    // ---- 車輪 ----
    double wheelbase = 2.6;    // m
    double track = 1.52;       // m（左右の車輪の中心の距離）
    double wheelRadius = 0.31; // m
    double wheelWidth = 0.21;  // m
    int treadNodes = 16;       // トレッドの 1 列のノード数（8..32）
    double wheelMass = 22.0;   // kg（1 輪。トレッドとハブに配る）
    double tireStiffness = 2.2e5;  // N/m（タイヤの縦ばね。空気圧ぶんのスポーク）
    double tireDamping = 600.0;    // N·s/m（同上）
    double tireFriction = 1.1;     // トレッドのノードの摩擦係数

    // ---- サス ----
    double suspStiffness = 38000.0;  // N/m（1 輪あたりの縦ばね）
    double suspDamping = 3200.0;     // N·s/m
    double suspTravel = 0.12;        // m（バンプストップまでの縮み / 伸び）
    double steerDeg = 34.0;          // 最大舵角（度、内輪。外輪はアッカーマンで小さい）

    // ---- パワートレイン（vehicle::Powertrain を流用）----
    DriveKind drive = DriveKind::Rear;
    double maxTorque = 280.0;    // Nm
    double maxRpm = 6800.0;
    double finalDrive = 3.9;
    double brakeTorque = 1800.0; // Nm（1 輪あたり）
    double dragArea = 0.7;       // Cd × A（m²）

    // ---- ソルバ ----
    int rate = 2000;  // Hz（ノードの積分の刻み。足りなければ自動で上げる = 上限 6000）

    // ---- 見た目 ----
    double tireColor[3] = {0.035, 0.035, 0.04};  // リニア
    double glassColor[3] = {0.02, 0.03, 0.04};
    bool showBeams = false;  // エディタカメラのビューにビームの線を出す（壊れ方の確認用）

    // 物理の網（と見た目のメッシュの形）に効く値が同じか。色とビームの表示は見た目だけなので
    // 比べない - これで比べると、走行中に「ビームを表示」や色を変えただけで車が設計の姿勢から
    // 作り直され、へこみが消える（作り直しの判定は SoftCarComponent がこれで行う）。
    bool samePhysics(const SoftCarDesc& o) const {
        return length == o.length && width == o.width && height == o.height &&
               floor == o.floor && beltline == o.beltline && cabinFront == o.cabinFront &&
               cabinRear == o.cabinRear && sections == o.sections && bodyMass == o.bodyMass &&
               stiffness == o.stiffness && damping == o.damping && deform == o.deform &&
               strength == o.strength && bodyFriction == o.bodyFriction &&
               wheelbase == o.wheelbase && track == o.track && wheelRadius == o.wheelRadius &&
               wheelWidth == o.wheelWidth && treadNodes == o.treadNodes &&
               wheelMass == o.wheelMass && tireStiffness == o.tireStiffness &&
               tireDamping == o.tireDamping && tireFriction == o.tireFriction &&
               suspStiffness == o.suspStiffness && suspDamping == o.suspDamping &&
               suspTravel == o.suspTravel && steerDeg == o.steerDeg && drive == o.drive &&
               maxTorque == o.maxTorque && maxRpm == o.maxRpm && finalDrive == o.finalDrive &&
               brakeTorque == o.brakeTorque && dragArea == o.dragArea && rate == o.rate;
    }
    // 全部（文書の往復の確認用）。
    bool operator==(const SoftCarDesc& o) const {
        return samePhysics(o) && tireColor[0] == o.tireColor[0] &&
               tireColor[1] == o.tireColor[1] && tireColor[2] == o.tireColor[2] &&
               glassColor[0] == o.glassColor[0] && glassColor[1] == o.glassColor[1] &&
               glassColor[2] == o.glassColor[2] && showBeams == o.showBeams;
    }
    bool operator!=(const SoftCarDesc& o) const { return !(*this == o); }
};

// 常識的な範囲に丸める（文書と /input は誰でも書けるので信じない）。有限でない値は
// 既定値。形の整合（床 < ベルト < 屋根、車輪が車体の長さに収まる）もここで取る。
inline SoftCarDesc clampSoftCar(SoftCarDesc s) {
    const SoftCarDesc d;
    auto cl = [](double v, double lo, double hi, double fb) {
        if (!std::isfinite(v)) return fb;
        return v < lo ? lo : (v > hi ? hi : v);
    };
    auto cli = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
    s.length = cl(s.length, 1.0, 12.0, d.length);
    s.width = cl(s.width, 0.6, 3.5, d.width);
    s.height = cl(s.height, 0.5, 4.0, d.height);
    s.floor = cl(s.floor, 0.05, s.height * 0.6, d.floor);
    s.beltline = cl(s.beltline, s.floor + 0.1, s.height - 0.05, (s.floor + s.height) * 0.5);
    s.cabinFront = cl(s.cabinFront, 0.0, 0.9, d.cabinFront);
    s.cabinRear = cl(s.cabinRear, s.cabinFront + 0.05, 1.0, d.cabinRear);
    s.sections = cli(s.sections, 4, 16);
    s.bodyMass = cl(s.bodyMass, 50.0, 40000.0, d.bodyMass);
    s.stiffness = cl(s.stiffness, 1.0e3, 1.0e8, d.stiffness);
    s.damping = cl(s.damping, 0.0, 1.0e4, d.damping);
    s.deform = cl(s.deform, 0.001, 1.0, d.deform);
    s.strength = cl(s.strength, 0.0, 5.0, d.strength);
    if (s.strength > 0.0 && s.strength < s.deform) s.strength = s.deform;
    s.bodyFriction = cl(s.bodyFriction, 0.0, 3.0, d.bodyFriction);
    s.wheelbase = cl(s.wheelbase, 0.4, s.length * 0.95, s.length * 0.6);
    s.track = cl(s.track, 0.3, 4.0, d.track);
    s.wheelRadius = cl(s.wheelRadius, 0.08, 1.5, d.wheelRadius);
    s.wheelWidth = cl(s.wheelWidth, 0.04, 1.0, d.wheelWidth);
    s.treadNodes = cli(s.treadNodes, 8, 32);
    s.wheelMass = cl(s.wheelMass, 1.0, 2000.0, d.wheelMass);
    s.tireStiffness = cl(s.tireStiffness, 1.0e3, 1.0e7, d.tireStiffness);
    s.tireDamping = cl(s.tireDamping, 0.0, 1.0e5, d.tireDamping);
    s.tireFriction = cl(s.tireFriction, 0.0, 3.0, d.tireFriction);
    s.suspStiffness = cl(s.suspStiffness, 1.0e3, 1.0e7, d.suspStiffness);
    s.suspDamping = cl(s.suspDamping, 0.0, 1.0e6, d.suspDamping);
    s.suspTravel = cl(s.suspTravel, 0.01, 1.0, d.suspTravel);
    s.steerDeg = cl(s.steerDeg, 0.0, 60.0, d.steerDeg);
    s.maxTorque = cl(s.maxTorque, 0.0, 20000.0, d.maxTorque);
    s.maxRpm = cl(s.maxRpm, 2000.0, 20000.0, d.maxRpm);
    s.finalDrive = cl(s.finalDrive, 0.5, 20.0, d.finalDrive);
    s.brakeTorque = cl(s.brakeTorque, 0.0, 50000.0, d.brakeTorque);
    s.dragArea = cl(s.dragArea, 0.0, 20.0, d.dragArea);
    s.rate = cli(s.rate, 500, 6000);
    for (int i = 0; i < 3; ++i) {
        s.tireColor[i] = cl(s.tireColor[i], 0.0, 1.0, d.tireColor[i]);
        s.glassColor[i] = cl(s.glassColor[i], 0.0, 1.0, d.glassColor[i]);
    }
    return s;
}

}  // namespace softcar
}  // namespace wizengine
