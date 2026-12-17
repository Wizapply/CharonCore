#include "formula/FormulaText.h"

namespace wizengine {
namespace formula {

// 標準ライブラリ。書式は FormulaText.h の def（数式のテキスト）で、どの計算式からも
// 呼べる。展開してから普通のノードになるので、C++ と LuaJIT の結果が一致するのは
// 組み込みの語彙と同じ。
//
// 約束:
//   * 本体が読めるのは引数・本体の変数・time / dt / pi だけ（利用者の式の名前に頼らない。
//     読むと読み込みでエラー）。中から呼べるのはライブラリの関数だけ。
//   * 利用者の式が同じ名前を def で書く・変数として代入するなら、その式では利用者の方が
//     勝つ（関数を足しても既存の式が壊れない）。
//   * 名前を変える・引数の並びを変えるのは避ける（既存のシーンの式が読めなくなる）。
//     足すのはよい。
//   * def の直前の「# 」の行がその関数の説明（仕様の一覧に出す）。「# ---- 」は節の見出し。
//   * 単位は SI、角度は rad、周波数は Hz。
//   * 状態を持つ関数（フィルタ・論理・時計）は呼び出しごとに別の状態で、最初の評価
//     （time = 0）で落ち着いた値から始まる（フィルタは入力そのまま、ハイパスは 0）。
const std::string& formulaLibraryText() {
    static const std::string text = R"FML(
# ---- 角度と単位
# 角度を -pi..pi に折り返す
def wrap(a) = atan2(sin(a), cos(a))
# 角度を 0..2pi に折り返す
def wrap2pi(a) -> y
  w = atan2(sin(a), cos(a))
  y = w + select(w < 0, 2 * pi, 0)
end
# 角度を -2pi..2pi に折り返す（4 ストロークの 1 サイクル = クランク 720 度）
def wrapcycle(a) = 2 * atan2(sin(a / 2), cos(a / 2))
# rad → 度
def deg(x) = x * 180 / pi
# 度 → rad
def rad(x) = x * pi / 180
# 角速度 rad/s → 回転数 rpm
def rpm(w) = w * 30 / pi
# 回転数 rpm → 角速度 rad/s
def radps(n) = n * pi / 30
# 速さ m/s → km/h
def kmh(v) = v * 3.6
# 速さ km/h → m/s
def mps(v) = v / 3.6

# ---- 数学
# x の 2 乗
def sq(x) = x * x
# 2 次元のベクトルの長さ
def hypot(x, y) = sqrt(x * x + y * y)
# 3 次元のベクトルの長さ
def norm3(x, y, z) = sqrt(x * x + y * y + z * z)
# 0..1 に収める
def clamp01(x) = clamp(x, 0, 1)
# x を a0..a1 から b0..b1 へ直線で写す（範囲の外はそのまま延ばす）
def remap(x, a0, a1, b0, b1) = b0 + (x - a0) * (b1 - b0) / (a1 - a0)
# e0..e1 で 0 から 1 へなめらかに上がる（3 次のエルミート）
def smoothstep(e0, e1, x) -> y
  t = clamp((x - e0) / (e1 - e0), 0, 1)
  y = t * t * (3 - 2 * t)
end
# 直交座標 → 極座標（r, th = 角度 rad）
def polar(x, y) -> (r, th)
  r = sqrt(x * x + y * y)
  th = atan2(y, x)
end
# 2 次元のベクトルを角度 a (rad) だけ左回りに回す
def rotate2(x, y, a) -> (xr, yr)
  c = cos(a)
  s = sin(a)
  xr = c * x - s * y
  yr = s * x + c * y
end

# ---- 論理と時間（0.5 より大きい = 真）
# x が真になった瞬間だけ 1（最初の評価で真なら 1）
def rising(x) = (x > 0.5) * (delay(x) < 0.5)
# x が偽になった瞬間だけ 1
def falling(x) = (x < 0.5) * (delay(x) > 0.5)
# x が前の評価より増えた瞬間だけ 1（key:名前 の押した回数から押した瞬間を取る）
def increased(x) = x > delay(x)
# 最初の評価のときの x の値を保つ（シミュレート開始時の位置など）
def initial(x) -> v
  v = select(time > 0, delay(v), x)
end
# trig が真の間は x、偽になったらその値を保つ（サンプルホールド）
def hold(x, trig) -> y
  y = select(trig, x, delay(y))
end
# set で 1、reset で 0 にして保つ（両方なら reset が勝つ）
def latch(set, reset) -> q
  q = select(reset, 0, select(set, 1, delay(q)))
end
# trig が真になるたびに 0 と 1 を切り替える
def toggle(trig) -> q
  qp = delay(q)
  q = select(rising(trig), 1 - qp, qp)
end
# x が hi を超えたら 1、lo を下回ったら 0、間は前の値（シュミットトリガ）
def hysteresis(x, lo, hi) -> q
  q = select(x > hi, 1, select(x < lo, 0, delay(q)))
end
# lo < x < hi なら 1
def inrange(x, lo, hi) = (x > lo) * (x < hi)
# on が真の間の経過時間 (s)。偽で 0 に戻る
def timer(on) -> t
  t = select(on, delay(t) + dt, 0)
end
# trig が真になった回数
def counter(trig) -> n
  n = delay(n) + rising(trig)
end
# trig が真になってから width 秒の間だけ 1（ワンショット）
def pulse(trig, width) -> y
  age = select(rising(trig), 0, delay(age, 1e300) + dt)
  y = age < width
end

# ---- 信号の発生（time = 制御器の実行開始からの時間）
# 時刻 t0 で 0 から amp へ上がるステップ
def stepat(t0, amp) = amp * (time > t0)
# 時刻 t0 から傾き slope で上がるランプ
def rampat(t0, slope) = slope * max(0, time - t0)
# 周波数 f (Hz) で回る位相 0..2pi（f を変えても飛ばない。最初の評価で 0）
def phase(f) -> ph
  ph = select(time > 0, wrap2pi(delay(ph) + 2 * pi * f * dt), 0)
end
# 正弦波 -1..1（周波数 f を変えても位相が飛ばない）
def sine(f) = sin(phase(f))
# 矩形波 -1 / 1
def square(f) = select(phase(f) < pi, 1, -1)
# のこぎり波 -1..1
def sawtooth(f) = phase(f) / pi - 1
# 三角波 -1..1
def triangle(f) = 1 - 2 * abs(phase(f) / pi - 1)
# 周波数を T 秒で f0 から f1 へ直線で上げる正弦波（チャープ）。T の後は f1 のまま
def chirp(f0, f1, T) -> y
  t = min(time, T)
  y = sin(2 * pi * (f0 * t + (f1 - f0) * t * t / (2 * T)) + 2 * pi * f1 * (time - t))
end

# ---- フィルタ（最初の評価で入力に落ち着いた状態から始まる）
# 一次遅れ（時定数 tau 秒）。厳密な離散化なので刻みが粗くても安定
def smooth(x, tau) -> y
  yp = select(time > 0, delay(y), x)
  y = yp + (x - yp) * (1 - exp(-dt / max(tau, 1e-9)))
end
# 一次のローパス（遮断周波数 fc Hz）
def lowpass(x, fc) -> y
  yp = select(time > 0, delay(y), x)
  y = yp + (x - yp) * (1 - exp(-2 * pi * fc * dt))
end
# 一次のハイパス（遮断周波数 fc Hz）
def highpass(x, fc) = x - lowpass(x, fc)
# 一次のバンドパス（flo..fhi Hz を通す）
def bandpass(x, flo, fhi) = lowpass(highpass(x, flo), fhi)
# 双 2 次フィルタ（直接形 I、y = b0 x + b1 x1 + b2 x2 - a1 y1 - a2 y2）。最初は直流で落ち着いた状態
def biquad(x, b0, b1, b2, a1, a2) -> y
  run = time > 0
  y0 = x * (b0 + b1 + b2) / max(1 + a1 + a2, 1e-12)
  x1 = select(run, delay(x), x)
  x2 = select(run, delay(x1), x)
  y1 = select(run, delay(y), y0)
  y2 = select(run, delay(y1), y0)
  y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
end
# 双 2 次フィルタの周波数の係数 K = tan(pi fc dt)（双一次変換のプリワープ。ナイキストの手前で頭打ち）
def bqk(fc) = tan(pi * clamp(fc * dt, 0, 0.49))
# 2 次のローパス（遮断周波数 fc Hz、減衰比 zeta。0.707 = バターワース）
def lowpass2(x, fc, zeta) -> y
  K = bqk(fc)
  nrm = 1 / (1 + 2 * zeta * K + K * K)
  b0 = K * K * nrm
  y = biquad(x, b0, 2 * b0, b0, 2 * (K * K - 1) * nrm, (1 - 2 * zeta * K + K * K) * nrm)
end
# 2 次のハイパス（遮断周波数 fc Hz、減衰比 zeta）
def highpass2(x, fc, zeta) -> y
  K = bqk(fc)
  nrm = 1 / (1 + 2 * zeta * K + K * K)
  y = biquad(x, nrm, -2 * nrm, nrm, 2 * (K * K - 1) * nrm, (1 - 2 * zeta * K + K * K) * nrm)
end
# 2 次のバンドパス（中心 fc Hz、Q = fc / 帯域幅。中心で利得 1）
def bandpass2(x, fc, q) -> y
  K = bqk(fc)
  nrm = 1 / (1 + K / q + K * K)
  b0 = K / q * nrm
  y = biquad(x, b0, 0, -b0, 2 * (K * K - 1) * nrm, (1 - K / q + K * K) * nrm)
end
# ノッチ（fc Hz だけを落とす、Q = fc / 帯域幅）
def notch(x, fc, q) -> y
  K = bqk(fc)
  nrm = 1 / (1 + K / q + K * K)
  b0 = (1 + K * K) * nrm
  a1 = 2 * (K * K - 1) * nrm
  y = biquad(x, b0, a1, b0, a1, (1 - K / q + K * K) * nrm)
end
# ローパスを通した微分（fc Hz より速い成分を抑える。最初の評価は 0）
def ddt(x, fc) -> d
  y = lowpass(x, fc)
  yp = select(time > 0, delay(y), y)
  d = (y - yp) / max(dt, 1e-9)
end
# 2 次のウォッシュアウト（加速度 a の fc Hz より遅い成分を逃がして、変位が流れないようにする。
# モーションベース・揺れの台）: 加速度・速度・変位。amax（定数）で加速度を頭打ち
def washout(a, fc, zeta, amax) -> (acc, vel, pos)
  w = 2 * pi * fc
  acc = saturate(a - 2 * zeta * w * vel - w * w * pos, -amax, amax)
  vel = integrate(acc)
  pos = integrate(vel)
end

# ---- 機械
# ピストンの上死点からの変位（クランク角 th rad、クランク半径 r、コンロッド長 l）
def piston_disp(th, r, l) = r * (1 - cos(th)) + l - sqrt(l * l - (r * sin(th))^2)
# ピストンの速度（クランクの角速度 w rad/s。上死点から離れる向きが正）
def piston_vel(th, w, r, l) -> v
  s = sin(th)
  v = r * w * s * (1 + r * cos(th) / sqrt(l * l - (r * s)^2))
end
# 筒の容積 m^3（ボア bore・ストローク stroke・コンロッド長 rod・圧縮比 cr、th = 上死点からの角）
def cyl_volume(th, bore, stroke, rod, cr) -> V
  A = pi * bore * bore / 4
  V = A * stroke / (cr - 1) + A * piston_disp(th, stroke / 2, rod)
end
# 外歯車どうしのかみ合い: 出力の角速度（歯数 zin → zout、向きは逆）
def gear_speed(w, zin, zout) = -w * zin / zout
# 遊星歯車: キャリヤの角速度（太陽 ws・内歯車 wr、歯数 zs・zr。ウィリスの式）
def planet_carrier(ws, wr, zs, zr) = (zs * ws + zr * wr) / (zs + zr)
# 遊星歯車: 内歯車の角速度（太陽 ws・キャリヤ wc）
def planet_ring(ws, wc, zs, zr) = ((zs + zr) * wc - zs * ws) / zr
# 遊星歯車: 太陽歯車の角速度（内歯車 wr・キャリヤ wc）
def planet_sun(wr, wc, zs, zr) = ((zs + zr) * wc - zr * wr) / zs

# ---- 物理
# ばね・ダンパの力（変位 x・速度 v・自然長の位置 rest・ばね定数 k・減衰係数 c）
def spring_damper(x, v, rest, k, c) = -k * (x - rest) - c * v
# 空気抵抗（速度 v、密度 rho、抗力係数 cd、面積 area）。速度と逆向き
def drag(v, rho, cd, area) = -0.5 * rho * cd * area * abs(v) * v
# 3 次元の空気抵抗（速度ベクトルと逆向きの力）
def drag3(vx, vy, vz, rho, cd, area) -> (fx, fy, fz)
  q = -0.5 * rho * cd * area * sqrt(vx * vx + vy * vy + vz * vz)
  fx = q * vx
  fy = q * vy
  fz = q * vz
end
# なめらかなクーロン摩擦（速度 v、垂直抗力 normal、摩擦係数 mu、vs より遅いと比例で弱まる）
def friction(v, normal, mu, vs) = -mu * normal * v / sqrt(v * v + vs * vs)
# ポリトロープ変化 p V^n = 一定（容積 v1 → v2 での圧力）
def polytropic(p1, v1, v2, n) = p1 * (v1 / v2)^n
# 乾燥空気の密度 kg/m^3（圧力 p Pa、温度 T K）
def air_density(p, T) = p / (287.05 * T)
# 運動エネルギー（質量 m、速さ v）
def kinetic(m, v) = 0.5 * m * v * v
# 仕事率 W（トルク × 角速度、力 × 速度）
def power(f, v) = f * v
)FML";
    return text;
}

}  // namespace formula
}  // namespace wizengine
