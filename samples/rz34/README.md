# RZ34 相当の車（assets/scenes/rz34.xml）

フェアレディ Z（RZ34、9AT）相当の「走る車」の見本で、**実車の記録と比べてモデルを確かめるデジタルツインの試験の道具**でもある。エンジン → AT → プロペラシャフト →
終減速とデフ → ドライブシャフト → 車輪 → タイヤ → 路面を全部 Chrono の中でつないである。
構成の説明は生成したシーン文書の先頭のコメントと `docs/dev/rz34.md`、試験の手順と結果の読み方（AI 向けも同じ）は
`docs/dev/rz34-twin.md`。

| ファイル | 中身 |
|---|---|
| `gen.py` | 寸法・質量・ばねの唯一の定義と、シーン文書の生成（V6 の機構と式は `assets/scenes/v6_engine.xml` から読む） |
| `meshes.py` | 部品のメッシュ（`assets/models/rz34/*.glb`）。サスペンションは `samples/double_wishbone/meshes.py` と同じ作り |
| `driver.txt` | 制御器 driver の数式（運転の入力・自動運転・TCS・ステアリング・AT の入力・アイドル補助）|
| `chassis.txt` | 制御器 chassis の数式（タイヤ・ブレーキ・ABS・VDC・ブレーキ LSD・スタビライザ・空気抵抗・計測） |
| `../../assets/formulas/lib/tire.fml` | タイヤとブレーキの関数ファイル（`use "lib/tire"`） |
| `../../assets/formulas/lib/vehicle.fml` | 運転の操作・スリップ制御・ABS・横滑り防止・空転側のブレーキ・車体の計算（rz34 と model3 で共用） |
| `../../assets/formulas/lib/vr30.fml` | エンジンの諸元と吸気・燃焼・ターボ・ECU・動弁（v6_engine.xml と共用） |
| `obd_log.py` | 実車の OBD の値を OBDLink MX+ から読んで CSV に残す（モデルと比べる用）|
| `twin.py` | その記録と、同じ車速で走らせたモデルを比べる（デジタルツインの試験。`result.json`・`report.html`）|
| `../../assets/data/rz34_obd_sample.csv` | 記録の見本。モデル自身の出力から作ったもので、**実車の値ではない** |

タイヤの見た目は車輪の剛体のソフトタイヤ（`<softtire>`、`src/components/SoftTireComponent`）。
ホイールのモデル（meshes.py）にはタイヤを入れない。式の力を `var:tire_<輪>.x/y/z` に書き、ソフトタイヤが
それで接地面をずらす。

## 作り直し

```
pip install manifold3d trimesh numpy scipy networkx
python gen.py --report      # 設計値（重心・ばね・予圧・スタビライザ・キャンバー / トー変化）
python meshes.py            # assets/models/rz34/*.glb
python gen.py --write       # assets/scenes/rz34.xml
```

v6_engine.xml を直したら（機構・燃焼の式）`gen.py --write` で取り込み直す。

## 頭の無い試験（バッチ実行）

```
cd build
Release/CharonCore.exe batch rz34 --until 14 --set program=1                       # 全開加速
Release/CharonCore.exe batch rz34 --until 12 --set program=1 --set launch_stop=1   # 100 km/h からフルブレーキ
Release/CharonCore.exe batch rz34 --until 16 --set program=3 --set cruise_kmh=60 --set steer_cmd=0.25   # 定常円
Release/CharonCore.exe batch rz34 --until 10 --set program=1 --set mu_left=0.25 --sweep blsd=0,1        # μ スプリット
Release/CharonCore.exe batch rz34 --until 7 --set program=1 --set mu_r=0.8         # 後輪の摩擦係数を下げる
```

## 実車の値を記録する

OBDLink MX+ を Windows の Bluetooth 設定でペアリングしてから（`pip install pyserial` が要る）:

```
python obd_log.py --probe                      # 車が対応する項目と今の値を 1 回表示
python obd_log.py --name idle_P --seconds 30   # build/obd/idle_P_<日時>.csv へ 30 秒記録
```

車へ送るのは現在の値の問い合わせ（モード 01）だけ。CSV は制御器の表（`<control><table>`）でそのまま読める。
記録は走った時刻と車速が残る個人のデータなので、リポジトリに入れない（`build/obd/` は対象外）。

## 実車とモデルを比べる（デジタルツインの試験）

```
python twin.py --selftest                                        # 道具の確認（約 2 分）
python twin.py --list ../../build/obd/drive_<日時>.csv            # 30 秒ごとの様子を見て区間を選ぶ
python twin.py ../../build/obd/drive_<日時>.csv --window 90:102 --window 215:227 --name before
python twin.py ../../build/obd/drive_<日時>.csv --window 90:102 --window 215:227 --set afr=14.7 --baseline ../../build/twin/before/result.json
```

モデルを記録の車速に合わせて走らせ、エンジン回転・吸気圧・空気量・燃料・ターボ回転などの差を出す。出力は
`build/twin/<名前>/`（`result.json` = 判定と差、`compare.csv` = 時刻ごとの値、`report.html` = グラフ）。

## 決めごと

* 座標は +Y 上・+X 右・前 = -Z、原点はホイールベースの中央の路面。エンジンは v6_engine.xml の
  座標から平行移動だけ（クランク軸が車の前後）。
* 設計姿勢 = 1G の釣り合い: 前後の重量配分から静止荷重を出し、タイヤのたわみぶん車輪の中心を
  下げ、コイルの予圧を仮想仕事で決める（シミュレートを始めても沈まない）。
* 姿勢から向きのベクトルを組むときは四元数（`body:<名前>.qw qx qy qz`）。オイラー角
  （`rx ry rz`）は車が ±X を向くと特異点で乱れる（タイヤの軸が狂って破綻した）。
* 公表値でない数値（車重、重心、ばね・ダンパ、スタビライザ、タイヤの係数、ブレーキ、LSD）は
  仮定。gen.py の冒頭にまとまっている。
