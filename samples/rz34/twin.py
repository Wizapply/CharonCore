"""実車の OBD の記録と、同じ車速で走らせたモデル（assets/scenes/rz34.xml）を比べる = デジタルツインの試験。

  python twin.py --list  <記録.csv>                       # 30 秒ごとの様子（どこを比べるか選ぶ）
  python twin.py <記録.csv> --window 90:120 --window 240:265   # その区間を走らせて比べる（窓ごとに並列）
  python twin.py <記録.csv> --window 90:120 --set ambient=9 --baseline <前の result.json>   # 直す前と比べる
  python twin.py --selftest                               # 道具の確認（モデル自身の出力を記録として渡す）
  python twin.py --describe                               # 比べる項目・許容差・変えられるパラメータを JSON で出す

記録は obd_log.py の CSV。モデルは記録の車速にアクセルとブレーキを自動で踏んで合わせて走り（driver.txt の
「実車の記録の再生」）、そのときのエンジン回転・吸気圧・空気量・燃料などを、記録の同じ時刻と比べる。

出力（既定 build/twin/<名前>/。リポジトリに入らない）:
  result.json   判定と項目ごとの差（AI・スクリプト用。形は docs/dev/rz34-twin.md）
  compare.csv   窓・時刻ごとの実車とモデルの値
  report.html   グラフ（人が見る用。このファイルだけで開ける）
終了コード: 0 = 全項目が許容差の中、1 = 外れた項目がある、2 = 実行できなかった。

必要なもの: Python の標準ライブラリと、ビルド済みの build/Release/CharonCore.exe。
"""
import argparse
import bisect
import concurrent.futures
import csv
import datetime
import html
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
SCENE = os.path.join(ROOT, "assets", "scenes", "rz34.xml")
SAMPLE = os.path.join(ROOT, "assets", "data", "rz34_obd_sample.csv")
SCHEMA = "rz34-twin/1"
LEAD_MAX = 25.0             # 助走の上限（driver.txt の 25 秒と同じ）
PRE = 5.0                   # 区間のこの秒数だけ前から流し始める（段・過給・ペダルが記録の流れに乗ってから比べる）
REPLAY = 4                  # driver の program の番号「実車の記録の再生」
MOVING = 30.0               # これより速いときだけ「回転 ÷ 車速」を比べる (km/h。下はトルコンの滑りで大きく動く)

# 比べる項目: 記録の列 → (見出し, 単位, モデルの列（計算式, scope の名前, 倍率）, 許容差, 差が出たときに疑う所)
# 許容差は平均の絶対差（MAE）の上限。("abs", 値) か ("rel", 実車の平均に対する割合)。None = 参考（判定しない）。
# --selftest で出る差（変速の瞬間のずれなど、モデルが完全に正しくても残る道具の誤差）より少し上に置いた目安。
SIGNALS = {
    "speed_kmh": ("車速", "km/h", ("driver", "speed_kmh", 1), ("abs", 2.0),
                  "再生の追従そのもの。ここが外れていたら他の項目は比べられない（driver.txt の u_replay の PI、"
                  "助走が間に合ったか = lead_s、モデルの加速・減速の限界）"),
    "rpm": ("エンジン回転数", "rpm", ("driver", "rpm", 1), ("abs", 120.0),
            "走行中なら段とロックアップ（rz34.xml の <transmission> の <shift>・<lockup>）、停車中なら"
            "アイドルの目標（driver.txt の 83.8 rad/s = 800 rpm）"),
    "rpm_per_kmh": ("回転 ÷ 車速", "rpm/(km/h)", None, ("abs", 2.5),
                    "選んでいる段の違いが階段状に出る。段が同じなのに一定の割合でずれるなら、終減速比か後輪の転がり半径"),
    "map_kpa": ("吸気圧（絶対圧）", "kPa", ("combustion", "boost_bar", 100), ("abs", 10.0),
                "同じ速さに要る力: 車重・転がり抵抗・空気抵抗（gen.py）、記録した道の坂と風。軽い負荷だけ"
                "ずれるなら lib/vr30.fml の intake_pressure の下限 35 kPa"),
    "maf_gs": ("吸入空気量", "g/s", ("combustion", "air_gs", 1), ("rel", 0.2),
               "吸気圧と回転が合っているのにずれるなら充填（lib/vr30.fml の bank・trapped_air）と動弁の時期（vtc_angle）"),
    "fuel_gs": ("燃料流量", "g/s", ("combustion", "fuel_gs", 1), ("rel", 0.2),
                "空気量が合っているのにずれるなら空燃比（param:afr の既定 12.5 は全開向けの濃さ。普通の走行の実車は"
                "ほぼ理論空燃比 14.7）と、アクセルを戻したときの燃料カット（firing）"),
    "turbo_rpm": ("ターボ回転数", "rpm", ("combustion", "turbo_krpm", 1000), ("rel", 0.3),
                  "param:turbo_inertia、lib/vr30.fml の turbine・compressor_pr"),
    "intake_c": ("吸気温度", "℃", ("combustion", "intake_C", 1), ("abs", 10.0),
                 "param:ambient（省くと記録の外気温を使う）・param:intercooler。センサの場所の違いもある"),
    "throttle_abs_pct": ("スロットル", "%", ("driver", "throttle_obd_pct", 1), None,
                         "参考。モデルのスロットルは吸気圧を直線で決める値で、実車のバタフライの角度ではない"),
}


class TwinError(RuntimeError):
    pass


# ---- 記録

def read_record(path):
    """obd_log.py の CSV → {列: [値]}。"""
    try:
        with open(path, encoding="utf-8-sig") as f:
            rows = list(csv.reader(l for l in f if l.strip() and not l.startswith("#")))
    except OSError as e:
        raise TwinError(f"記録を読めません: {e}")
    if len(rows) < 3:
        raise TwinError(f"{path}: 行がありません")
    head = [h.strip() for h in rows[0]]
    if len(set(head)) != len(head) or not {"time", "speed_kmh", "rpm"} <= set(head):
        raise TwinError(f"{path}: 列 time・speed_kmh・rpm が要ります（あるのは {', '.join(head)}）")
    try:
        data = [[float(x) for x in r] for r in rows[1:]]
    except ValueError as e:
        raise TwinError(f"{path}: 数値でない所があります（{e}）")
    if any(len(r) != len(head) for r in data):
        raise TwinError(f"{path}: 列の数がそろっていない行があります")
    rec = {h: [r[i] for r in data] for i, h in enumerate(head)}
    if any(b <= a for a, b in zip(rec["time"], rec["time"][1:])):
        raise TwinError(f"{path}: time が増えていない所があります")
    return rec


def cut(rec, a, b):
    """a〜b 秒を切り出す（時刻は記録のまま）。"""
    i, j = bisect.bisect_left(rec["time"], a), bisect.bisect_right(rec["time"], b)
    if j - i < 20:
        raise TwinError(f"区間 {a:g}:{b:g} に記録が {j - i} 行しかありません"
                        f"（記録は {rec['time'][0]:.1f}〜{rec['time'][-1]:.1f} 秒）")
    return {k: v[i:j] for k, v in rec.items()}


def smooth(ts, xs, sigma=0.4):
    """時刻をずらさないならし（ガウス）。車速の階段を、アクセルの指令に使えるなめらかさにする。"""
    out = []
    for t in ts:
        i, j = bisect.bisect_left(ts, t - 3 * sigma), bisect.bisect_right(ts, t + 3 * sigma)
        w = [math.exp(-0.5 * ((ts[k] - t) / sigma) ** 2) for k in range(i, j)]
        out.append(sum(a * b for a, b in zip(w, xs[i:j])) / sum(w))
    return out


def speed_step(rec):
    """記録の車速の刻み (km/h)。車によって 1 か 2。"""
    d = [abs(b - a) for a, b in zip(rec["speed_kmh"], rec["speed_kmh"][1:]) if b != a]
    return min(max(min(d), 1.0), 4.0) if d else 1.0


def mean(xs):
    return sum(xs) / len(xs)


def list_windows(rec, step=30.0):
    print("  区間 (秒)     車速 (km/h)   回転の中央値   吸気圧の最大   様子")
    a = rec["time"][0]
    while a < rec["time"][-1] - 1:
        i, j = bisect.bisect_left(rec["time"], a), bisect.bisect_left(rec["time"], a + step)
        v = rec["speed_kmh"][i:j]
        if len(v) > 1:
            d = v[-1] - v[0]
            kind = "停車" if max(v) == 0 else "加速" if d > 10 else "減速" if d < -10 else \
                "ほぼ一定" if max(v) - min(v) <= 10 else "増減あり"
            top = f"{max(rec['map_kpa'][i:j]):6.0f} kPa" if "map_kpa" in rec else "      -   "
            print(f"  {a:5.0f}:{a + step:<5.0f}  {min(v):5.0f} 〜 {max(v):<5.0f}"
                  f"  {sorted(rec['rpm'][i:j])[(j - i) // 2]:8.0f} rpm   {top}     {kind}")
        a += step


# ---- モデルを走らせる

def scene_params():
    """rz34.xml の制御盤のパラメータ {名前: 属性}。"""
    return {p.get("name"): dict(p.attrib) for p in ET.parse(SCENE).getroot().find("control").findall("param")}


def check_build(exe):
    """実行に使う build/ の中身がリポジトリと同じか（違うと直したつもりの式で走らない）。"""
    if not os.path.isfile(exe):
        raise TwinError(f"{exe} がありません。先に Release でビルドしてください（docs/dev/build.md）")
    build = os.path.dirname(os.path.dirname(os.path.abspath(exe)))
    lib = os.path.join("assets", "formulas", "lib")
    for name in sorted(os.listdir(os.path.join(ROOT, lib))):
        texts = []
        for base in (ROOT, build):
            try:
                with open(os.path.join(base, lib, name), encoding="utf-8") as f:
                    texts.append(f.read())
            except OSError:
                texts.append(None)
        if texts[0] != texts[1]:
            raise TwinError(f"{lib}/{name} が build の中の物と違います。ビルドし直してください（assets/ が写されます）")
    return build


def write_csv(path, cols):
    names = list(cols)
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(names)
        for row in zip(*(cols[n] for n in names)):
            w.writerow([f"{x:.4f}".rstrip("0").rstrip(".") for x in row])


def run_model(build, exe, table, sets, tag, raw):
    """table（時刻 0 から始まる記録）を再生し、モデルの {(計算式, scope): 値の列} と走行の情報を返す。"""
    name = f"twin_tmp_{os.getpid()}_{tag}"
    scene = os.path.join(build, "assets", "scenes", name + ".xml")
    data = os.path.join(build, "assets", "data", name + ".csv")
    out = os.path.join(raw, tag)
    try:
        write_csv(data, table)
        with open(SCENE, encoding="utf-8") as f:
            text = f.read()
        text, n = re.subn(r'(<table name="obd" file=")[^"]*(")', rf"\g<1>data/{name}.csv\g<2>", text)
        if n != 1:
            raise TwinError("rz34.xml に表 obd がありません（gen.py --write で作り直してください）")
        with open(scene, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
        cmd = [exe, "batch", name, "--until", f"{LEAD_MAX + table['time'][-1] + 2:.2f}", "--every", "4", "--out", out,
               "--formula", "driver", "--formula", "combustion"]
        for k, v in {**sets, "program": REPLAY, "obd_stop": 1}.items():
            cmd += ["--set", f"{k}={v:.9g}"]
        p = subprocess.run(cmd, cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           encoding="utf-8", errors="replace")
    finally:
        for path in (scene, data):
            if os.path.exists(path):
                os.remove(path)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "log.txt"), "w", encoding="utf-8") as f:
        f.write(p.stdout)
    tail = "\n".join(p.stdout.splitlines()[-8:])
    try:
        with open(os.path.join(out, "summary.csv"), encoding="utf-8-sig") as f:
            summary = next(csv.DictReader(f))
    except (OSError, StopIteration):
        raise TwinError(f"モデルを走らせられませんでした（終了コード {p.returncode}）\n{tail}")
    cols = {}
    for formula in ("driver", "combustion"):
        with open(os.path.join(out, "run_0001", formula + ".csv"), encoding="utf-8-sig") as f:
            rows = csv.reader(f)
            keep = [(i, h[6:]) for i, h in enumerate(next(rows)) if h.startswith("scope:")]
            for _, h in keep:
                cols[formula, h] = []
            for r in rows:
                for i, h in keep:
                    cols[formula, h].append(float(r[i]))
    # 流している間だけ（助走を捨てる）
    run = cols["driver", "obd_run"]
    first = next((i for i, x in enumerate(run) if x > 0.5), None)
    if first is None:
        raise TwinError("記録の再生が始まりませんでした")
    # 最後まで流すと driver の scene:stop で止まる（バッチの status は paused か stopped）
    if p.returncode or summary["status"] not in ("paused", "stopped") or cols["driver", "obd_time"][-1] < table["time"][-1] - 0.1:
        raise TwinError(f"モデルが記録の最後まで走りませんでした（status = {summary['status']}）\n{tail}")
    warn = [l.split(" WARN ", 1)[1].strip() for l in p.stdout.splitlines() if " WARN " in l]
    info = {"wall_s": round(float(summary["wall_s"]), 1),
            "lead_s": round(float(summary["t_end"]) - cols["driver", "obd_time"][-1], 2),
            "warnings": warn}
    return {k: v[first:] for k, v in cols.items()}, info


def model_at(cols, ts, half=0.1):
    """記録の各時刻の前後 half 秒のモデルの平均（燃焼 1 回ごとの脈動をならす）→ {記録の列: 値}。"""
    mt = cols["driver", "obd_time"]
    spans = []
    for t in ts:
        i, j = bisect.bisect_left(mt, t - half), bisect.bisect_right(mt, t + half)
        i = min(i, len(mt) - 1)
        spans.append((i, max(j, i + 1)))
    out = {}
    for name, (_, _, src, _, _) in SIGNALS.items():
        if src:
            xs = cols[src[0], src[1]]
            out[name] = [mean(xs[i:j]) * src[2] for i, j in spans]
    return out


# ---- 比べる

def ratio(cols):
    return [r / v if v > MOVING else math.nan for r, v in zip(cols["rpm"], cols["speed_kmh"])]


def compare(real, model):
    """項目ごとの差。real / model = {列: 値}（同じ時刻）。"""
    out = {}
    for name, (label, unit, _, tol, look) in SIGNALS.items():
        if name not in real:
            continue
        pairs = [(a, b) for a, b in zip(real[name], model[name]) if math.isfinite(a) and math.isfinite(b)]
        if len(pairs) < 10:
            continue
        a, b = [p[0] for p in pairs], [p[1] for p in pairs]
        d = [y - x for x, y in pairs]
        ma, mb = mean(a), mean(b)
        sa, sb = math.sqrt(mean([(x - ma) ** 2 for x in a])), math.sqrt(mean([(x - mb) ** 2 for x in b]))
        corr = mean([(x - ma) * (y - mb) for x, y in pairs]) / (sa * sb) if sa > 1e-9 and sb > 1e-9 else None
        mae = mean([abs(x) for x in d])
        limit = None if tol is None else tol[1] if tol[0] == "abs" else tol[1] * abs(ma)
        out[name] = {
            "label": label, "unit": unit, "n": len(pairs),
            "real_mean": round(ma, 3), "model_mean": round(mb, 3), "bias": round(mb - ma, 3), "mae": round(mae, 3),
            "rmse": round(math.sqrt(mean([x * x for x in d])), 3),
            "p50_abs": round(sorted(abs(x) for x in d)[len(d) // 2], 3),
            "p95_abs": round(sorted(abs(x) for x in d)[int(0.95 * (len(d) - 1))], 3),
            "corr": None if corr is None else round(corr, 3),
            "mae_limit": None if limit is None else round(limit, 3), "ok": None if limit is None else mae <= limit,
            "look": look}
    return out


def print_table(signals, base=None):
    print(f"  {'項目':<14}{'実車':>10}{'モデル':>10}{'平均の差':>10}{'MAE':>9}{'許容差':>9}  判定" + ("   前の MAE" if base else ""))
    for name, s in signals.items():
        mark = "参考" if s["ok"] is None else "○" if s["ok"] else "×"
        limit = "-" if s["mae_limit"] is None else f"{s['mae_limit']:.2f}"
        old = (base or {}).get(name)
        change = s["mae"] / max(old["mae"], 1e-9) - 1 if old else 0
        word = "ほぼ同じ" if abs(change) < 0.03 else "改善" if change < 0 else "悪化"
        more = f"   {old['mae']:.2f}（{word}）" if old else ""
        print(f"  {name:<16}{s['real_mean']:>10.2f}{s['model_mean']:>10.2f}{s['bias']:>+10.2f}{s['mae']:>9.2f}{limit:>9}  {mark}{more}")


# ---- 人が見るグラフ（HTML 1 枚、外のファイルを読まない）

PAGE = """<!doctype html><html lang="ja"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>__TITLE__</title><style>
:root{--page:#f9f9f9;--card:#fff;--ink:#191919;--sub:#666;--grid:#e7e7e7;--real:#257de0;--model:#f47230}
@media(prefers-color-scheme:dark){:root{--page:#0b0b0b;--card:#191919;--ink:#efefef;--sub:#9c9c9c;--grid:#303030;--real:#338ced;--model:#e76624}}
body{margin:24px auto;max-width:960px;padding:0 16px;background:var(--page);color:var(--ink);font:14px/1.6 system-ui,sans-serif}
h1{font-size:20px}h2{font-size:15px;margin:0}.sub{color:var(--sub)}.card{background:var(--card);border-radius:8px;padding:12px 16px;margin:12px 0;overflow-x:auto}
table{border-collapse:collapse;width:100%}td,th{padding:4px 10px;text-align:right;border-bottom:1px solid var(--grid);font-variant-numeric:tabular-nums;white-space:nowrap}
td:first-child,th:first-child{text-align:left}th{color:var(--sub);font-weight:500}svg{display:block;width:100%;height:auto;outline-offset:4px}
.key span{margin-right:16px}.key i{display:inline-block;width:16px;border-top:2px solid;vertical-align:middle;margin-right:6px}
.read{min-height:1.6em;color:var(--sub)}.read b{color:var(--ink)}text{fill:var(--sub);font-size:11px}</style>
<h1>__TITLE__</h1><p class="sub">__SUB__</p><div class="card">__TABLE__</div>
<p class="key"><span><i style="border-color:var(--real)"></i>実車（OBD の記録）</span><span><i style="border-color:var(--model)"></i>モデル</span></p>
<div id="charts"></div><script>const D=__DATA__;
const NS="http://www.w3.org/2000/svg",W=900,H=190,L=52,R=8,T=8,B=22,el=(n,a,p)=>{const e=document.createElementNS(NS,n);for(const k in a)e.setAttribute(k,a[k]);p&&p.appendChild(e);return e};
const near=(ts,x)=>{let b=0;ts.forEach((t,i)=>{if(Math.abs(t-x)<Math.abs(ts[b]-x))b=i});return b};
for(const c of D){const box=document.createElement("div");box.className="card";const h=document.createElement("h2");h.textContent=c.title;box.appendChild(h);
const read=document.createElement("div");read.className="read";box.appendChild(read);const s=el("svg",{viewBox:`0 0 ${W} ${H}`,tabindex:0,role:"img","aria-label":c.title},box);
const all=c.real.concat(c.model).filter(v=>v!==null);let lo=Math.min(...all),hi=Math.max(...all);const raw=(hi-lo||1)/4,p=10**Math.floor(Math.log10(raw)),st=[1,2,5,10].find(k=>k*p>=raw)*p;lo=Math.floor(lo/st)*st;hi=Math.max(Math.ceil(hi/st)*st,lo+st);
const t0=c.t[0],t1=c.t[c.t.length-1],X=t=>L+(t-t0)/(t1-t0)*(W-L-R),Y=v=>T+(hi-v)/(hi-lo)*(H-T-B);
for(let v=lo;v<=hi+st/2;v+=st){el("line",{x1:L,x2:W-R,y1:Y(v),y2:Y(v),stroke:"var(--grid)"},s);el("text",{x:L-6,y:Y(v)+4,"text-anchor":"end"},s).textContent=+v.toFixed(6)}
for(let k=0;k<=6;k++){const t=t0+(t1-t0)*k/6;el("text",{x:X(t),y:H-6,"text-anchor":k==0?"start":k==6?"end":"middle"},s).textContent=t.toFixed(0)+" 秒"}
for(const k of["real","model"]){let d="",up=true;c[k].forEach((v,i)=>{if(v===null){up=true;return}d+=(up?"M":"L")+X(c.t[i]).toFixed(1)+" "+Y(v).toFixed(1);up=false});el("path",{d,fill:"none",stroke:`var(--${k})`,"stroke-width":2,"stroke-linejoin":"round"},s)}
const cur=el("line",{y1:T,y2:H-B,stroke:"var(--sub)",visibility:"hidden"},s);let at=0;
const show=i=>{at=Math.max(0,Math.min(c.t.length-1,i));cur.setAttribute("x1",X(c.t[at]));cur.setAttribute("x2",X(c.t[at]));cur.setAttribute("visibility","visible");read.textContent=c.t[at].toFixed(1)+" 秒　";
for(const[k,n]of[["real","実車"],["model","モデル"]]){const b=document.createElement("b");b.textContent=c[k][at]===null?"-":c[k][at];read.append(n+" ",b,"　")}};
s.addEventListener("pointermove",e=>{const r=s.getBoundingClientRect();show(near(c.t,t0+((e.clientX-r.left)/r.width*W-L)/(W-L-R)*(t1-t0)))});
s.addEventListener("focus",()=>show(at));s.addEventListener("keydown",e=>{if(e.key==="ArrowRight")show(at+1);if(e.key==="ArrowLeft")show(at-1)});
document.getElementById("charts").appendChild(box)}</script></html>"""


def write_report(path, result, windows):
    esc = html.escape
    rows = ["<tr><th>項目</th><th>実車の平均</th><th>モデルの平均</th><th>平均の絶対差</th><th>許容差</th><th>判定</th></tr>"]
    for s in result["signals"].values():
        mark = "参考" if s["ok"] is None else "○ 許容差の中" if s["ok"] else "× 外れ"
        limit = "-" if s["mae_limit"] is None else f"{s['mae_limit']:g}"
        rows.append(f"<tr><td>{esc(s['label'])} ({esc(s['unit'])})</td><td>{s['real_mean']:g}</td><td>{s['model_mean']:g}</td>"
                    f"<td>{s['mae']:g}</td><td>{limit}</td><td>{mark}</td></tr>")
    clean = lambda xs: [round(x, 3) if math.isfinite(x) else None for x in xs]
    data = [{"title": f"{s['label']} ({s['unit']})　{w['from']:g}〜{w['to']:g} 秒", "t": clean(w["real"]["time"]),
             "real": clean(w["real"][name]), "model": clean(w["model"][name])}
            for name, s in result["signals"].items() for w in windows]
    page = PAGE.replace("__TITLE__", esc(f"実車とモデルの比較: {result['record']['file']}"))
    page = page.replace("__SUB__", esc("記録の車速に合わせてモデルを走らせ、同じ時刻の値を比べたもの。許容差は目安。"))
    page = page.replace("__TABLE__", "<table>" + "".join(rows) + "</table>")
    page = page.replace("__DATA__", json.dumps(data, ensure_ascii=False).replace("</", "<\\/"))
    with open(path, "w", encoding="utf-8") as f:
        f.write(page)


# ---- 全体

def git_commit():
    try:
        q = lambda *a: subprocess.run(["git", "-C", ROOT, *a], capture_output=True, encoding="utf-8", check=True).stdout.strip()
        dirty = q("status", "--porcelain", "--ignore-submodules=all", "--", "assets", "samples/rz34")
        return q("rev-parse", "--short=8", "HEAD") + ("+変更あり" if dirty else "")
    except (OSError, subprocess.CalledProcessError):
        return None


def evaluate(path, windows, sets, exe, jobs, out, baseline=None):
    """記録と窓の一覧 → result.json の中身（ファイルも書く）。"""
    rec = read_record(path)
    build = check_build(exe)
    known = scene_params()
    bad = [k for k in sets if k not in known or k in ("program", "obd_stop")]
    if bad:
        raise TwinError(f"--set に使えない名前: {', '.join(bad)}（一覧は --describe）")
    sets = dict(sets)
    if "ambient" not in sets and "ambient_c" in rec:        # 外気温は記録のもの
        p = known["ambient"]
        sets["ambient"] = min(max(round(mean(rec["ambient_c"])), float(p["min"])), float(p["max"]))
    base = None
    if baseline:
        try:
            with open(baseline, encoding="utf-8") as f:
                old = json.load(f)
            base = old["signals"]
            same = old["schema"] == SCHEMA and [[w["from"], w["to"]] for w in old["windows"]] == [list(w) for w in windows] \
                and old["record"]["file"] == os.path.basename(path)
        except (OSError, ValueError, KeyError, TypeError) as e:
            raise TwinError(f"--baseline を読めません: {e}")
        if not same:
            raise TwinError("--baseline は、同じ記録・同じ --window の result.json を指定してください")
    parts = [cut(rec, a, b) for a, b in windows]            # 比べる所
    feeds = [cut(rec, a - PRE, b) for a, b in windows]      # 流す所
    sigma = 0.4 * speed_step(rec)                           # 刻みが粗いほど段が長く続くので、広くならす
    raw = tempfile.mkdtemp(prefix="rz34_twin_")
    try:
        def one(i):
            ts = feeds[i]["time"]
            table = {"time": [t - ts[0] for t in ts], "speed_kmh": smooth(ts, feeds[i]["speed_kmh"], sigma), "rpm": feeds[i]["rpm"]}
            return run_model(build, exe, table, sets, f"w{i + 1}", raw)
        with concurrent.futures.ThreadPoolExecutor(max(1, min(jobs, len(windows)))) as pool:
            ran = list(pool.map(one, range(len(windows))))
        done = []
        for (a, b), real, feed, (cols, info) in zip(windows, parts, feeds, ran):
            model = model_at(cols, [t - feed["time"][0] for t in real["time"]])
            real = {**real, "rpm_per_kmh": ratio(real)}
            model["rpm_per_kmh"] = ratio(model)
            done.append({"from": a, "to": b, "info": info, "real": real, "model": model})
    finally:
        shutil.rmtree(raw, ignore_errors=True)
    join = lambda side: {k: [x for w in done for x in w[side][k]] for k in done[0][side]}
    signals = compare(join("real"), join("model"))
    if base:
        for name, s in signals.items():
            if name in base:
                s["baseline_mae"] = base[name]["mae"]
    failed = [n for n, s in signals.items() if s["ok"] is False]
    result = {
        "schema": SCHEMA, "created": datetime.datetime.now().isoformat(timespec="seconds"),
        "verdict": "fail" if failed else "pass", "failed": failed,
        "trusted": signals["speed_kmh"]["ok"],              # 車速が追えていなければ他の項目は比べられない
        "record": {"file": os.path.basename(path), "rows": sum(len(p["time"]) for p in parts),
                   "missing": [n for n, s in SIGNALS.items() if s[2] and n not in rec]},
        "model": {"scene": "rz34", "commit": git_commit(), "set": sets},
        "signals": signals,
        "windows": [{"from": w["from"], "to": w["to"], **w["info"], "mae":
                     {n: s["mae"] for n, s in compare(w["real"], w["model"]).items()}} for w in done]}
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "result.json"), "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=1)
    names = list(signals)
    with open(os.path.join(out, "compare.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["window", "time"] + [f"{n}_{s}" for n in names for s in ("real", "model")])
        for i, d in enumerate(done, 1):
            for k, t in enumerate(d["real"]["time"]):
                w.writerow([i, f"{t:.3f}"] + [f"{d[s][n][k]:.4g}" if math.isfinite(d[s][n][k]) else ""
                                               for n in names for s in ("real", "model")])
    write_report(os.path.join(out, "report.html"), result, done)
    return result, base


def make_sample(exe):
    """モデル自身を決まった車速で走らせ、出力を OBD の記録の形（12 回/秒、実物と同じ刻み）にして assets/data/ へ書く。"""
    build = check_build(exe)
    dt, steps = 0.085, 410
    ts = [i * dt for i in range(steps)]
    points = [(0, 0), (3, 0), (11, 45), (16, 45), (21, 70), (26, 70), (34, 25), (99, 25)]
    def speed(t):
        for (t0, v0), (t1, v1) in zip(points, points[1:]):
            if t <= t1:
                return v0 + (v1 - v0) * (t - t0) / (t1 - t0)
    raw = tempfile.mkdtemp(prefix="rz34_twin_")
    try:
        cols, _ = run_model(build, exe, {"time": ts, "speed_kmh": smooth(ts, [speed(t) for t in ts], 0.6),
                                         "rpm": [0.0] * steps}, {"ambient": 25}, "sample", raw)
    finally:
        shutil.rmtree(raw, ignore_errors=True)
    m = model_at(cols, ts)
    grid = {"rpm": 0.25, "speed_kmh": 1, "map_kpa": 1, "maf_gs": 1 / 32, "fuel_gs": 0.02, "turbo_rpm": 10,
            "intake_c": 1, "throttle_abs_pct": 100 / 255}
    out = {"time": ts, **{n: [round(x / g) * g for x in m[n]] for n, g in grid.items()}, "ambient_c": [25.0] * steps}
    write_csv(SAMPLE, out)
    with open(SAMPLE, encoding="utf-8", newline="") as f:
        text = f.read().replace("\r\n", "\n")
    with open(SAMPLE, "w", encoding="utf-8", newline="\n") as f:
        f.write("# RZ34 model output in the OBD log format (samples/rz34/twin.py --make-sample). NOT a real car recording.\n" + text)
    shutil.copyfile(SAMPLE, os.path.join(build, "assets", "data", os.path.basename(SAMPLE)))
    print(os.path.relpath(SAMPLE, ROOT))


def describe():
    skip = ("program", "obd_stop", "flame", "ignition_sound", "cruise_kmh", "steer_cmd", "launch_rpm", "launch_stop")
    print(json.dumps({
        "schema": SCHEMA, "scene": os.path.relpath(SCENE, ROOT).replace("\\", "/"), "doc": "docs/dev/rz34-twin.md",
        "signals": {n: {"label": s[0], "unit": s[1], "model": s[2] and f"{s[2][0]}/scope:{s[2][1]} x {s[2][2]}",
                        "mae_limit": s[3] and {"kind": s[3][0], "value": s[3][1]}, "look": s[4]} for n, s in SIGNALS.items()},
        "params": {n: {k: p.get(k) for k in ("label", "value", "min", "max") if p.get(k) is not None}
                   for n, p in scene_params().items() if n not in skip}}, ensure_ascii=False, indent=1))


def pair_arg(text, sep, what):
    a, found, b = text.partition(sep)
    if not found or not a:
        raise TwinError(f"{what} の書き方が違います: {text}")
    return a, b


def number(text, what):
    try:
        v = float(text)
    except ValueError:
        v = math.nan
    if not math.isfinite(v):
        raise TwinError(f"{what} は数値で書いてください: {text}")
    return v


def main():
    for s in (sys.stdout, sys.stderr):
        s.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description="実車の OBD の記録と RZ34 のモデルを比べる（デジタルツインの試験）")
    ap.add_argument("record", nargs="?", help="obd_log.py の CSV")
    ap.add_argument("--list", action="store_true", help="30 秒ごとの様子を出す（走らせない）")
    ap.add_argument("--window", action="append", default=[], metavar="始め:終わり", help="比べる区間（秒）。いくつでも")
    ap.add_argument("--set", action="append", default=[], metavar="名前=値", help="制御盤のパラメータを変えて走らせる")
    ap.add_argument("--baseline", help="前の result.json（同じ記録・同じ区間）と差を比べる")
    ap.add_argument("--name", help="出力フォルダの名前（省くと記録の名前と日時）")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "twin"), help="出力の置き場")
    ap.add_argument("--jobs", type=int, default=3, help="同時に走らせる窓の数（既定 3）")
    ap.add_argument("--exe", default=os.path.join(ROOT, "build", "Release", "CharonCore.exe"))
    ap.add_argument("--describe", action="store_true", help="項目・許容差・パラメータを JSON で出す")
    ap.add_argument("--selftest", action="store_true", help="見本の記録（モデル自身の出力）で道具を確かめる")
    ap.add_argument("--make-sample", action="store_true", help="見本の記録を作り直す（モデルを直したとき）")
    a = ap.parse_args()
    if a.describe:
        describe()
        return 0
    if a.make_sample:
        make_sample(a.exe)
        return 0
    if a.selftest:
        a.record, a.window, a.name = SAMPLE, a.window or ["0:17", "17:34.7"], a.name or "selftest"
    if not a.record:
        ap.error("記録の CSV を指定してください")
    if a.list:
        list_windows(read_record(a.record))
        return 0
    if not a.window:
        raise TwinError("--window 始め:終わり（秒）を指定してください（--list で様子を見て選ぶ）")
    windows = []
    for text in a.window:
        x, y = (number(v, "--window") for v in pair_arg(text, ":", "--window"))
        if y - x < 3:
            raise TwinError("--window は 3 秒以上にしてください")
        windows.append((x, y))
    sets = {k: number(v, "--set") for k, v in (pair_arg(t, "=", "--set") for t in a.set)}
    name = a.name or f"{os.path.splitext(os.path.basename(a.record))[0]}_{datetime.datetime.now():%Y%m%d_%H%M%S}"
    if not re.fullmatch(r"[\w.-]+", name):
        raise TwinError("--name は英数字と _ - . だけです")
    out = os.path.normpath(os.path.join(a.out, name))
    total = sum(y - x for x, y in windows)
    print(f"{len(windows)} 区間・{total:.0f} 秒ぶんを走らせます（実時間の約 0.2 倍 + 助走。同時に {min(a.jobs, len(windows))} 本）", flush=True)
    result, base = evaluate(a.record, windows, sets, a.exe, a.jobs, out, a.baseline)
    print_table(result["signals"], base)
    if not result["trusted"]:
        print("注意: 車速が記録に追従できていないので、他の項目の差は当てになりません")
    for w in result["windows"]:
        for text in w["warnings"]:
            print("モデルの警告:", text)
    print(f"判定: {'許容差の中' if result['verdict'] == 'pass' else '外れた項目 ' + ', '.join(result['failed'])}\n{os.path.join(out, 'result.json')}")
    return 0 if result["verdict"] == "pass" else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(2)
    except TwinError as e:
        print(f"エラー: {e}", file=sys.stderr)
        sys.exit(2)
