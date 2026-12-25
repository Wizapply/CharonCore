# ヘキサポッド（見本 `assets/scenes/hexapod.xml`。`samples/hexapod/`）

スチュワートプラットフォーム型のモーションシミュレータ。B 点・P 点の座標とシリンダ長から、
既存のジョイントと計算式だけで組んだ（エンジンへの追加は無い）。寸法と仮定の唯一の定義は
`samples/hexapod/hexgeom.py`、文書は `gen.py`、部品は `meshes.py`（可動範囲・仮定・確認の数字は同じ
フォルダの README）。

- **機構**: 脚ごとに B 点 universal・`act1..6` = slide の位置モータ・P 点 ball（冗長なし）。ボディは
  `<geom type="mesh" collision="none" inertia>` = 見た目と慣性だけで当たらない。原点は重心に置く
  （組み込みの物理は `com` を使わない）。開始の姿勢 = ホームポジション（530.225 mm）。
- **回転盤**（無限回転）: 輪の上に hinge の速度モータ `table`（axis = -Y = 右回りが正、範囲なし）。指令は
  `var:table_use` = 速さ（`var:cmd_table`）/ 向き（近い方へ）/ 通算の角度（`var:cmd_table_angle`）で、角度も
  速度モータの指令に直す（`angle_drive`）。寸法・質量・上限は全部仮定。XR カメラ ride は回転盤に載る。
- **制御器 4 本**（一覧の順）: `external`（共有メモリ → `var:ext_<軸>`、状態の送り返し）→ `csv`（下の CSV 再生）→
  `motion`（手動 / 順送り / 正弦 / 合成波 / 外部入力 → `var:cmd_<軸>`・`var:lift`）→ `hexapod`（逆運動学・計測）。関数は
  `lib/hexapod.fml`。
- **外部入力**（送り手の見本は `samples/hexapod/hexapod_shm.py`、チャンネルの一覧は README）: 送り手が 6 軸を
  書いた後に `hexapod.count` を増やす = 値が揃った印と生存の印。0.5 秒変わらなければ中立へ戻す。
  受けた値は**平均した間隔の 2 倍**をかけてつなぐ: 間隔ちょうどだと、届く時刻の揺れ（エンジンは 1/240 秒ごとに
  まとめて進む）が速度の段になり、26〜79 mG の余計な加速度が出た（いまは約 7 mG）。
- **CSV 再生**（動かし方 5。窓は `samples/hexapod/csv_player.py`）: 表 `motion` の `DOF_1〜6 Extension (in)`（0 = ホーム、
  仮定）を姿勢に直さずシリンダの長さへそのまま渡し（`var:csv_w` で姿勢の指令と混ぜる）、`Yaw (deg)` は回転盤の通算の
  角度。再生の時刻は式が持ち（`table:motion.time` に書く）、操作はパラメータ `csv_play` / `csv_reset`（使い終わると式が
  0 に戻す）、状態は `var:csv_state`。窓は HTTP（`POST /table`・`edit.param.set`・`/scene`）だけを使う。`POST /table` は
  フォーム形式の Content-Type だと 8 KB で断られる（413）ので `application/octet-stream` で送る。
- **位置モータへは加速度を制限した長さを渡す**（`cylinder_drive`）: 目標の長さを範囲で切るだけだと
  端で瞬時に止まり、170 kN の力が出た。範囲外の指令は先に姿勢ごと縮める（`hexa_shrink`）。
- **向き**: 前 = -Z（仮定、`FRONT`）。ロール = 右下がり・ピッチ = 頭上げ・ヨー = 右回りが正。
- **未**: HMD での確認、起動 / 格納を外から行う口、継手の許容角、実機の質量・速さの上限、回転盤の実寸。
