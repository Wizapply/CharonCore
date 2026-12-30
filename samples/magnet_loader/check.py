"""自動搬送・再吸着・低位置での横移動で、磁力のつり合いと飛び出しを検査する。"""
import argparse
import csv
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

import numpy as np


def check(run, settings, case="auto"):
    with (run / "magnet.csv").open() as stream:
        names = next(csv.reader(stream))
        data = np.loadtxt(stream, delimiter=",", ndmin=2)
    duration = 24 if case == "repeat" else 12
    if not np.isfinite(data).all() or data[-1, 0] < duration - 0.1:
        raise ValueError(f"{run}: incomplete or non-finite samples")

    def col(name):
        return data[:, names.index(name)]

    bodies = [n[:-2] for n in names if n.startswith("body:") and n.endswith(".x")]

    def vectors(prefix, axes="xyz"):
        return np.stack([np.column_stack([col(f"{b}.{prefix}{a}") for a in axes])
                         for b in bodies], axis=1)

    # 通電を切ってから床で跳ねるケースも含め、電磁石と全鉄片を最後まで見る。
    time = col("time")
    dt = np.diff(time)[:, None]
    if abs(time[0]) > 0.005 or not np.allclose(dt, 1/240, atol=2e-7):
        raise ValueError(f"{run}: expected consecutive 240 Hz samples (--every 1)")
    pos = vectors("")
    speed = (np.linalg.norm(np.diff(pos, axis=0), axis=2) / dt).max()
    q = vectors("q", "wxyz")
    dots = np.abs((q[1:]*q[:-1]).sum(axis=2))
    spin = (2*np.arccos(np.clip(dots, 0, 1)) / dt).max()
    if speed > 8 or spin > 150:
        raise ValueError(f"{run}: runaway motion: {speed:.2f} m/s, {spin:.1f} rad/s")

    # 鉄片と電磁石の全出力を同じ原点に換算。CSV は有効数字 9 桁。
    forces = vectors("f")
    torques = vectors("t") + np.cross(pos, forces)
    residuals = [np.linalg.norm(v.sum(axis=1), axis=1).max() for v in (forces, torques)]
    if max(residuals) > 1e-4:
        raise ValueError(f"{run}: unbalanced magnetic loads {residuals}")

    on = col("var:energized") > 0
    if "power" in settings and on.any() != bool(int(settings["power"])):
        raise ValueError(f"{run}: power setting was not applied")
    if "coupling" in settings and not np.all(col("param:coupling") == float(settings["coupling"])):
        raise ValueError(f"{run}: coupling setting was not applied")
    if on[-1] or np.any(forces[~on]) or np.any(torques[~on]):
        raise ValueError(f"{run}: magnetic loads after release")
    coupled = on & (col("param:coupling") > 0)
    for signal in ("scope:mutual_mT", "scope:dipole_N"):
        if not np.array_equal(col(signal) > 0, coupled):
            raise ValueError(f"{run}: unexpected {signal}")
    count = col("scope:lifted")
    windows = {"auto": [(5, 7.8)], "drag": [(10, 10.5)], "repeat": [(7, 10.5), (18.5, 21)]}
    # 落下中の片も浮上数に短時間含まれるので、同じ鉄片が巻き上げ後も床から離れているか確認する。
    heights = pos[:, [b.startswith("body:iron") for b in bodies], 1]
    held = []
    for a, b in windows[case]:
        interval = (time >= a) & (time < b)
        continuous = np.all(heights[interval] > 0.3, axis=0).sum()
        held.append(min(continuous, count[interval].min()))
    if count[-1] or (not on.any() and count.any()):
        raise ValueError(f"{run}: pickup or release failed")
    if (on.any() or case != "auto") and min(held) < (8 if case == "auto" else 5):
        raise ValueError(f"{run}: insufficient continuous pickup {held}")
    if case == "repeat" and count[(time >= 11.5) & (time < 12)].any():
        raise ValueError(f"{run}: second pickup or intermediate release failed")
    print(f"{run}: held {list(map(int, held))}, {speed:.2f} m/s, {spin:.1f} rad/s, "
          f"peak field {col('scope:mutual_mT').max():.3f} mT, "
          f"peak force {col('scope:dipole_N').max():.3f} N, "
          f"residuals {residuals[0]:.3g} N / {residuals[1]:.3g} Nm")


def check_batch(path, case="auto"):
    with (path / "summary.csv").open() as stream:
        runs = list(csv.DictReader(stream))
    if not runs or any(row["status"] != "ok" for row in runs):
        raise ValueError("Missing or unsuccessful runs")
    for row in runs:
        check(path / f"run_{int(row['run']):04}", row, case)


def stress(out, case):
    # 配信中の XML のコピーで目標と通電時刻だけを変える。拘束・制御・磁力は本番と同じ。
    scenes = Path("assets/scenes")
    doc = ET.parse(scenes / "magnet_loader.xml")
    targets = {
        "tx": "0",
        "ty": "select((time >= 0.3 and time < 4.5) or (time >= 12 and time < 16), 0.02, 0.92)",
        "switch": "time < 10.5 or (time >= 14.7 and time < 21)",
    }
    if case == "drag":
        targets.update(tx="(time >= 3 and time < 5) - (time >= 5 and time < 8)",
                       ty="select(time >= 0.3 and time < 8.5, 0.02, 0.92)",
                       troll_deg="20*(time >= 4 and time < 8)")
    for src in doc.findall('asset/formula[@name="hoist"]/source'):
        name, _, expr = src.get("line").partition(" = ")
        if name in targets:
            src.set("line", f"{name} = select(auto, {targets.pop(name)}, {expr})")
    if targets:
        raise ValueError(f"Missing hoist targets: {list(targets)}")
    exe = Path("Release/CharonCore.exe") if Path("Release/CharonCore.exe").exists() else Path("CharonCore")
    with tempfile.NamedTemporaryFile(dir=scenes, prefix="loader_", suffix=".xml", delete=False) as f:
        path = Path(f.name)
    try:
        doc.write(path, encoding="utf-8", xml_declaration=True)
        subprocess.run([exe.resolve(), "batch", path.stem, "--until", "12" if case == "drag" else "24",
                        "--set", "mode=0", "--every", "1", "--out", out], check=True)
        check_batch(out, case)
    finally:
        path.unlink()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("batch", type=Path)
    parser.add_argument("--stress", action="store_true")
    args = parser.parse_args()
    if args.stress:
        for case in ("drag", "repeat"):
            stress(args.batch / case, case)
    else:
        check_batch(args.batch)
