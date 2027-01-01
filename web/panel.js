// Charon web UI: 制御盤。Scene タブの先頭の枠（ポーズ・リセットと同じ）の最後の「🎛 制御盤（コントローラ）」で
// 別ウィンドウを開き、制御器の一覧（有効・周期・状態とエラー / 警告・付け外し）・
// パラメータ（スライダー / スイッチ）・メーター（scope:* の現在値）・グラフ
// （文書の <control><chart>）を並べる。制御器の操作の口はここと 🧮 タイルの
// 右クリックだけ（World タブにあった「制御器」節は廃止）。
//
// 窓の見出しの ▶ プレイ / ⏸ ポーズ / ■ ストップ / ⟲ リセット と速さで、シミュレーションを回す・
// 止める・始め直す・スローにする（プレイはエディタならシミュレートを始め、一時停止中なら
// 再開する。■ ストップ = エディタへ戻る、はエディタのある起動だけ）。一時停止と速さは
// /stats の paused / timeScale を窓が自分で読む。
//
// **単独のページとしても開ける**（panel.html + panel-host.js。Window モードの
// http://127.0.0.1:<port>/ = /cam0/ はこれ）: そのときは panelMountHere() が今の
// ページに同じ中身を組み、元のページに開く 🧮 / 📝 / 📈 と盤の編集は出さない。
//
// app.js / controlcore.js / control.js の後ろに読む古典スクリプト。窓の中身はこのページの JS が
// 直接組み立てる（window.open('') の空のページは同じオリジンなので DOM を触れる）
// = 窓の側にはスクリプトも状態も無く、サーバーへの送信もデータの取得もこのページ
// の send / fetch を使う。窓の中のボタンは addEventListener で結ぶ（onclick=
// 文字列は窓の側のグローバルで評価されて関数が見えないため）。
//
// サーバー側の約束:
//   /scene の formulas.params … [{name, value, min, max, label, step}]
//   /scene の formulas.charts … [{title, signals:["計算式/入出力の名前"], span}]
//   /control?since=N        … 記録の差分（スコープと同じ。since は窓ごとに別）
//   /scene の formulas.controllers … [{formula, period, enabled}]、control … 実行状態
//   /scene の formulas.tables / tableFiles … 表（<control><table>）と選べる CSV、
//   control.tables … 読み込んだ結果（長さ・列・エラー）
//   edit.table.set {name, file}（どのカメラからでも可）、POST table?name=&file=（本文 = CSV。
//   エディタのある起動ではエディタカメラのページだけ）
//   edit.param.set（どのカメラからでも可）、edit.chart.add / set / remove と
//   edit.control.add / remove / set（エディタカメラのページのみ。サーバーが判定）

  const PANEL_COLORS = ['#5aa9ff', '#f2a65a', '#6fd08c', '#e86f8a', '#b48cf2',
                        '#e8d36a', '#5fd4d4', '#d98f5f', '#9aa4b5', '#f07fd2'];
  const PANEL_MAX_ROWS = 300000;   // 1 制御器あたり窓に持つ行数の上限
  const PANEL_ALL_SEC = 120;       // span = 0（全部）のグラフが参照する記録の長さ
  const panel = {
    win: null, timer: null, since: 0, run: -1, data: {}, polling: false,
    standalone: false, stats: null, statsAt: 0, statsBusy: false,
    paramsKey: '', metersKey: '', chartsKey: '', ctlKey: '', varsKey: '', msgKey: '', tablesKey: '', editing: -1,
    tableNote: {}, meterEls: {},
    varEls: {}, edit: false,
    chartEls: [], dirty: true,
  };

  // 時間の速さの選択肢（app.js の TIME_SCALES と同じ。単独のページには app.js が無い）。
  const PANEL_SPEEDS = ['max', 16, 4, 2, 1, 0.5, 0.25, 0.1, 0.05, 0.02, 0.01];
  const panelSpeedLabel = (v) => v === 'max' ? '最速' : (v >= 0.1 ? +v.toFixed(2) : +v.toFixed(3)) + 'x';

  const PANEL_HTML = `<!doctype html>
<html lang="ja"><head><meta charset="utf-8"><title>制御盤 - Charon</title>
<style>
  :root { color-scheme: dark; }
  * { box-sizing: border-box; }
  body { margin: 0; background: #14171c; color: #d7dce4; font: 13px system-ui, sans-serif;
         -webkit-user-select: none; user-select: none; }
  input, textarea, [contenteditable]:not([contenteditable="false"]) {
    -webkit-user-select: text; user-select: text;
  }
  header { position: sticky; top: 0; z-index: 2; display: flex; flex-wrap: wrap; align-items: center;
           gap: 6px 10px;
           padding: 8px 12px; background: #1c2027; border-bottom: 1px solid #2c323c; }
  header .ttl { font-weight: 600; font-size: 14px; white-space: nowrap; }
  header .state, header button, header .spd { white-space: nowrap; }
  header .scn { color: #9aa3b0; }
  header .state { font-size: 12px; padding: 2px 8px; border-radius: 10px; background: #2a2f38; }
  header .state.run { background: #1f4a2f; color: #8fe0a8; }
  header .state.pause { background: #4a3f1f; color: #f2d48a; }
  header .sp { flex: 1; }
  header .spd { display: inline-flex; align-items: center; gap: 4px; color: #9aa3b0; font-size: 12px; }
  header select { background: #2a303a; color: #d7dce4; border: 1px solid #3a414d; border-radius: 4px;
                  padding: 3px 4px; font: inherit; }
  header .grp { display: inline-flex; gap: 4px; }
  header button.play:not(:disabled) { background: #2c5b3a; border-color: #47935c; color: #eafbee; }
  button { background: #2a303a; color: #d7dce4; border: 1px solid #3a414d; border-radius: 4px;
           padding: 4px 9px; cursor: pointer; font: inherit; }
  button:hover { background: #343b47; }
  button:disabled { opacity: .45; cursor: default; }
  section { padding: 10px 12px 4px; }
  h2 { margin: 0 0 8px; font-size: 12px; font-weight: 600; color: #9aa3b0; letter-spacing: .03em; }
  .hint { color: #7d8693; font-size: 12px; }
  .params { display: grid; grid-template-columns: repeat(auto-fill, minmax(230px, 1fr)); gap: 8px; }
  .pcard { background: #1c2027; border: 1px solid #2c323c; border-radius: 6px; padding: 8px 10px; }
  .pcard .top { display: flex; align-items: baseline; gap: 6px; }
  .pcard .lbl { font-weight: 600; }
  .pcard .nm { color: #7d8693; font-size: 11px; font-family: ui-monospace, monospace; display: block; }
  .pcard .val { margin-left: auto; font-size: 20px; color: #f2c66d; font-variant-numeric: tabular-nums; }
  .pcard input[type=range] { width: 100%; margin: 8px 0 2px; }
  .pcard .rng { display: flex; justify-content: space-between; color: #6f7884; font-size: 11px; }
  .sw { display: inline-flex; align-items: center; gap: 8px; cursor: pointer; margin-top: 6px; }
  /* チェックボックス（本体の style.css と同じ見た目）。 */
  input[type="checkbox"] {
    -webkit-appearance: none; appearance: none;
    flex: 0 0 auto; position: relative; display: inline-grid; place-content: center;
    width: 16px; height: 16px; margin: 0; padding: 0; vertical-align: -3px;
    border: 1.5px solid #4b515c; border-radius: 4px; background: #1a1c21;
    cursor: pointer; transition: background-color .12s, border-color .12s, box-shadow .12s;
  }
  input[type="checkbox"]::after {
    content: ''; width: 9px; height: 5px; margin-top: -2px;
    border: solid #fff; border-width: 0 0 2px 2px; transform: rotate(-45deg) scale(0);
    transition: transform .12s ease-out;
  }
  input[type="checkbox"]:hover:not(:disabled) { border-color: #7a8291; }
  input[type="checkbox"]:checked { background: #3f7be0; border-color: #3f7be0; }
  input[type="checkbox"]:checked:hover:not(:disabled) { background: #5590ec; border-color: #5590ec; }
  input[type="checkbox"]:checked::after { transform: rotate(-45deg) scale(1); }
  input[type="checkbox"]:indeterminate { background: #3f7be0; border-color: #3f7be0; }
  input[type="checkbox"]:indeterminate::after {
    width: 8px; height: 0; margin: 0; border-width: 0 0 2px 0; transform: none;
  }
  input[type="checkbox"]:focus-visible { outline: none; box-shadow: 0 0 0 3px rgba(63, 123, 224, .35); }
  input[type="checkbox"]:disabled { opacity: .4; cursor: default; }
  .sw input { display: none; }
  .sw .knob { width: 40px; height: 22px; border-radius: 11px; background: #3a414d; position: relative;
              transition: background .15s; }
  .sw .knob::after { content: ''; position: absolute; left: 3px; top: 3px; width: 16px; height: 16px;
                     border-radius: 50%; background: #d7dce4; transition: left .15s; }
  .sw input:checked + .knob { background: #3d8b5a; }
  .sw input:checked + .knob::after { left: 21px; }
  .meters { display: grid; grid-template-columns: repeat(auto-fill, minmax(140px, 1fr)); gap: 6px; }
  .meter { background: #1c2027; border: 1px solid #2c323c; border-radius: 6px; padding: 6px 8px; }
  .meter .nm { font-size: 11px; color: #9aa3b0; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .meter .v { font-size: 18px; font-variant-numeric: tabular-nums; color: #e4e8ef; }
  .meter .f { font-size: 10px; color: #6f7884; }
  .charts { display: grid; grid-template-columns: repeat(auto-fill, minmax(420px, 1fr)); gap: 10px;
            align-items: start; }
  .chart { background: #1c2027; border: 1px solid #2c323c; border-radius: 6px; padding: 6px 8px; }
  .chart .head { display: flex; align-items: center; gap: 6px; }
  .chart .head .t { font-weight: 600; flex: 1; }
  .chart .head button { padding: 1px 6px; font-size: 12px; }
  .chart canvas { width: 100%; height: 190px; display: block; margin-top: 4px; }
  .chart .lg { display: flex; flex-wrap: wrap; gap: 4px 12px; margin-top: 4px; font-size: 11.5px; }
  .chart .lg span.c { display: inline-block; width: 10px; height: 3px; margin-right: 4px; vertical-align: middle; }
  .chart .lg b { font-weight: 500; color: #f2c66d; margin-left: 4px; font-variant-numeric: tabular-nums; }
  .edit { margin-top: 6px; padding: 6px; background: #161a20; border: 1px solid #2c323c; border-radius: 4px; }
  .edit .row { display: flex; gap: 6px; align-items: center; margin-bottom: 6px; }
  .edit input[type=text] { flex: 1; background: #0f1216; color: #d7dce4; border: 1px solid #3a414d;
                           border-radius: 3px; padding: 3px 6px; }
  .edit input[type=number] { width: 80px; background: #0f1216; color: #d7dce4; border: 1px solid #3a414d;
                             border-radius: 3px; padding: 3px 6px; }
  .edit .grp { margin: 4px 0; }
  .edit .grp .g { color: #9aa3b0; font-size: 11px; margin: 4px 0 2px; }
  .edit label { display: inline-flex; align-items: center; gap: 3px; margin: 1px 10px 1px 0; font-size: 12px; }
  button.on { background: #3d5f8b; border-color: #5a83b8; }
  .pedit { margin-top: 8px; padding-top: 6px; border-top: 1px dashed #333a45; font-size: 12px; }
  .pedit .row { display: flex; align-items: center; gap: 5px; margin-bottom: 5px; flex-wrap: wrap; }
  .pedit input[type=text] { flex: 1; min-width: 80px; }
  .pedit input[type=text], .pedit input[type=number] { background: #0f1216; color: #d7dce4;
      border: 1px solid #3a414d; border-radius: 3px; padding: 2px 5px; font: inherit; }
  .pedit input[type=number] { width: 64px; }
  .pedit .sp { flex: 1; }
  .pedit button { padding: 1px 7px; font-size: 12px; }
  .pcard.add { border-style: dashed; }
  .seg { display: flex; flex-wrap: wrap; gap: 4px; margin-top: 8px; }
  .seg button { flex: 1 0 auto; padding: 4px 8px; }
  .seg button.on { background: #3d8b5a; border-color: #58b07a; color: #fff; }
  .params.editing { grid-template-columns: repeat(auto-fill, minmax(290px, 1fr)); }
  .pedit label { display: inline-flex; align-items: center; gap: 4px; margin-left: 8px; }
  .pcard.add h3 { margin: 0 0 6px; font-size: 12px; color: #9aa3b0; font-weight: 600; }
  .ctls { display: grid; grid-template-columns: repeat(auto-fill, minmax(290px, 1fr)); gap: 8px; }
  .ccard { background: #1c2027; border: 1px solid #2c323c; border-radius: 6px; padding: 7px 10px; }
  .ccard.off { opacity: .6; }
  .ccard .top { display: flex; align-items: center; gap: 6px; }
  .ccard .nm { font-weight: 600; flex: 1; min-width: 0; overflow: hidden; text-overflow: ellipsis;
               white-space: nowrap; }
  .ccard .top button { padding: 1px 6px; font-size: 12px; }
  .ccard .sub { display: flex; align-items: center; gap: 6px; margin-top: 5px; color: #9aa3b0;
                font-size: 12px; }
  .ccard .sub input { width: 72px; background: #0f1216; color: #d7dce4; border: 1px solid #3a414d;
                      border-radius: 3px; padding: 2px 5px; font: inherit; }
  .ccard .st { margin-left: auto; font-variant-numeric: tabular-nums; }
  .ccard .st.err { color: #e7a0a0; }
  .ccard .msgs { margin-top: 5px; font: 11px/1.5 ui-monospace, monospace; color: #c9b27a;
                 white-space: pre-wrap; word-break: break-all; }
  .ccard .msgs.err { color: #e7a0a0; }
  .ccard.add { border-style: dashed; }
  .ccard.add h3 { margin: 0 0 6px; font-size: 12px; color: #9aa3b0; font-weight: 600; }
  .ccard.add .row { display: flex; gap: 6px; align-items: center; margin-top: 6px; flex-wrap: wrap; }
  .msgbar { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; }
  .msgbar button { padding: 5px 12px; }
  .msgbar input { background: #0f1216; color: #d7dce4; border: 1px solid #3a414d; border-radius: 3px;
                padding: 4px 6px; font: inherit; width: 140px; }
  .tcard .row { display: flex; gap: 6px; align-items: center; margin-top: 6px; flex-wrap: wrap; }
  .tcard select { flex: 1; min-width: 160px; background: #0f1216; color: #d7dce4;
                  border: 1px solid #3a414d; border-radius: 3px; padding: 4px 5px; font: inherit; }
  .tcard .info { margin-top: 6px; color: #9aa3b0; font-size: 12px; }
  .tcard .note { margin-top: 4px; font-size: 12px; color: #8fe0a8; white-space: pre-wrap; }
  .tcard .err { color: #e7a0a0; }
  .tcard.drop { border-color: #5a83b8; background: #20303f; }
  .tables { display: grid; grid-template-columns: repeat(auto-fill, minmax(340px, 1fr)); gap: 8px; }
  .keys { color: #7d8693; font-size: 12px; padding: 4px 12px 12px; }
  .keys b { color: #c3c9d2; font-weight: 600; }
  .ccard.add select { flex: 1; min-width: 120px; background: #0f1216; color: #d7dce4;
                      border: 1px solid #3a414d; border-radius: 3px; padding: 3px 5px; font: inherit; }
</style></head>
<body>
<header>
  <span class="ttl">🎛 制御盤</span><span class="scn" id="scn"></span>
  <span class="state" id="state"></span><span class="sp"></span>
  <span class="grp">
    <button id="bPlay" class="play" title="シミュレートを始める / 一時停止から再開する">▶ プレイ</button>
    <button id="bPause" title="一時停止する（時間を止める）">⏸ ポーズ</button>
    <button id="bStop" title="エディタへ戻る（止めて置いた姿勢へ）">■ ストップ</button>
    <button id="bReset" title="置いた姿勢から始め直す">⟲ リセット</button>
  </span>
  <label class="spd" title="時間の速さ（スローモーション。物理の結果は速さによらず同じ）">速さ
    <select id="speed"></select></label>
  <button id="bEdit" title="制御盤を編集する（エディタモードのみ）: パラメータの追加・表示名・範囲・刻み・並び、グラフの追加・編集">✎ 編集</button>
  <button id="bSave" title="シーンを保存する（制御盤の構成もシーンの XML に入る）">💾 保存</button>
</header>
<section><h2>制御器（🧮 計算式をシミュレート中に回す）</h2><div id="ctls" class="ctls"></div></section>
<section><h2>パラメータ（式からは param:名前）</h2><div id="params" class="params"></div></section>
<section id="secTables" hidden><h2>表（CSV。式からは table:名前.列名。地震波形・走行ログなど）</h2>
  <div id="tables" class="tables"></div></section>
<section id="secMsg" hidden><h2>メッセージ（イベントの「メッセージを受けたら」へ送る。シミュレート中のみ）</h2>
  <div id="msgs" class="msgbar"></div></section>
<section><h2>メーター（scope: の現在値）</h2><div id="meters" class="meters"></div></section>
<section><h2>変数（var: の現在値。制御器の間で共有）</h2><div id="vars" class="meters"></div></section>
<section><h2>グラフ <button id="bAddChart" title="グラフを追加（シーンに保存される）">＋ グラフ</button></h2>
  <div id="charts" class="charts"></div></section>
</body></html>`;

  function openControlPanel() {
    if (panel.win && !panel.win.closed) { panel.win.focus(); return; }
    const w = window.open('', 'charonControlPanel', 'width=1000,height=780,resizable=yes,scrollbars=yes');
    if (!w) {
      uiAlert('ポップアップがブロックされました。このサイトのポップアップを許可してください。');
      return;
    }
    w.document.open();
    w.document.write(PANEL_HTML);
    w.document.close();
    panelWire(w);
  }
  // 単独のページ（panel.html）: 今のページに同じ中身を組む。document.write は読み込み後に
  // 呼ぶとページごと置き換わる（このスクリプトも消える）ので、DOMParser で組んで差し込む。
  function panelMountHere() {
    panel.standalone = true;
    const doc = new DOMParser().parseFromString(PANEL_HTML, 'text/html');
    document.title = doc.title;
    document.head.querySelectorAll('style').forEach((e) => e.remove());
    for (const st of doc.head.querySelectorAll('style')) document.head.appendChild(st);
    document.body.innerHTML = doc.body.innerHTML;
    panelWire(window);
  }
  function panelWire(w) {
    panel.win = w;
    bindControlKeys(() => sceneData && sceneData.mode === 'simulate' &&
      !w.document.activeElement?.matches('input, textarea, select, [contenteditable]'), w);
    panel.since = 0; panel.run = -1; panel.data = {};
    panel.paramsKey = panel.metersKey = panel.chartsKey = panel.ctlKey = panel.varsKey = '';
    panel.msgKey = panel.tablesKey = '';
    panel.tableNote = {};
    panel.editing = -1; panel.dirty = true;
    const $ = (id) => w.document.getElementById(id);
    $('bPlay').addEventListener('click', panelPlay);
    $('bPause').addEventListener('click', panelPause);
    $('bStop').addEventListener('click', () => setMode('editor'));
    $('bReset').addEventListener('click', () => send('reset'));
    const spd = $('speed');
    spd.innerHTML = PANEL_SPEEDS.map((v) =>
      '<option value="' + v + '">' + panelSpeedLabel(v) + '</option>').join('');
    spd.addEventListener('change', () => {
      if (spd.value === 'max') {
        send('timescale', { max: true });
        if (panel.stats) panel.stats.turbo = true;
        return;
      }
      const v = Math.min(64, Math.max(0.01, +spd.value || 1));
      send('timescale', { scale: v });
      if (panel.stats) { panel.stats.timeScale = v; panel.stats.turbo = false; }
    });
    $('bAddChart').addEventListener('click', panelAddChart);
    $('bEdit').addEventListener('click', () => {
      panel.edit = !panel.edit;
      panel.paramsKey = panel.chartsKey = panel.ctlKey = '';  // 組み直す
      if (!panel.edit) panel.editing = -1;
    });
    $('bSave').addEventListener('click', panelSave);
    if (!panel.timer) panel.timer = setInterval(panelTick, 120);
    panelTick();
  }
  function closeControlPanel() {
    // 単独のページでは窓 = このページそのもの（閉じない）。
    if (!panel.standalone && panel.win && !panel.win.closed) panel.win.close();
    panel.win = null;
    if (panel.timer) clearInterval(panel.timer);
    panel.timer = null;
  }
  // このページを離れたら窓も閉じる（窓の中身はこのページの JS が描いているため）。
  window.addEventListener('beforeunload', closeControlPanel);

  function panelOpen() { return panel.win && !panel.win.closed; }

  function panelTick() {
    if (!panelOpen()) { closeControlPanel(); return; }
    panelPoll();
    panelPollStats();
    panelRenderHead();
    panelRenderControllers();
    panelRenderParams();
    panelRenderTables();
    panelRenderCharts();
    panelRenderMeters();
    panelRenderVars();
    panelRenderMessages();
    if (panel.dirty) { panel.dirty = false; panelPaint(); }
  }

  // ---- データ（/control の差分。スコープとは別の since）---------------------
  async function panelPoll() {
    if (panel.polling) return;
    panel.polling = true;
    try {
      // 追いつくまで続けて取る（1 回 4000 行まで）。
      for (let k = 0; k < 8; ++k) {
        const r = await fetch('control?since=' + panel.since);
        if (!r.ok) break;
        const d = await r.json();
        if (d.run !== panel.run) { panel.run = d.run; panel.data = {}; }
        let got = 0;
        for (const s of d.series || []) {
          let cur = panel.data[s.formula];
          if (!cur || JSON.stringify(cur.names) !== JSON.stringify(s.names)) {
            cur = panel.data[s.formula] = { names: s.names, rows: [] };
          }
          for (const row of s.rows) cur.rows.push(row);
          got += s.rows.length;
        }
        const live = (d.series || []).map((s) => s.formula);
        for (const f of Object.keys(panel.data)) if (!live.includes(f)) delete panel.data[f];
        panel.since = d.seq || panel.since;
        if (got) panel.dirty = true;
        if (got < 3000) break;
      }
      panelTrim();
    } catch (e) { /* 次のティックで */ }
    panel.polling = false;
  }
  // 持つ長さ = その制御器を参照するグラフの最大の表示幅（全部 = PANEL_ALL_SEC）。
  function panelTrim() {
    const keep = {};
    for (const c of panelCharts()) {
      for (const id of c.signals || []) {
        const f = id.slice(0, id.indexOf('/'));
        const want = c.span > 0 ? c.span : PANEL_ALL_SEC;
        keep[f] = Math.max(keep[f] || 0, want);
      }
    }
    for (const f of Object.keys(panel.data)) {
      const rows = panel.data[f].rows;
      if (!rows.length) continue;
      const sec = (keep[f] || 1) + 1;
      const tEnd = rows[rows.length - 1][0];
      let cut = lowerBound(rows, tEnd - sec);
      cut = Math.max(cut, rows.length - PANEL_MAX_ROWS);
      if (cut > 0) rows.splice(0, cut);
    }
  }
  function lowerBound(rows, t) {
    let lo = 0, hi = rows.length;
    while (lo < hi) { const m = (lo + hi) >> 1; if (rows[m][0] < t) lo = m + 1; else hi = m; }
    return lo;
  }
  function panelCharts() {
    return (sceneData && sceneData.formulas && sceneData.formulas.charts) || [];
  }
  // 選べる信号: 制御器の入出力（走らせる前でもコンパイル結果から）+ 記録の列。
  function panelSignalChoices() {
    const out = {};
    const run = (sceneData && sceneData.control && sceneData.control.controllers) || [];
    for (const c of run) out[c.formula] = (c.inputs || []).concat(c.outputs || []);
    for (const f of Object.keys(panel.data)) {
      const have = out[f] || [];
      for (const n of panel.data[f].names) if (!have.includes(n)) have.push(n);
      out[f] = have;
    }
    return out;
  }
  // メーターと凡例の数字: 桁数を大きさに合わせる。ほぼ 0（1e-9 未満）は 0 と出す
  // （-9.61e-14 のような積分の残りかすを見せない）。
  function panelNum(v) {
    const a = Math.abs(v);
    if (!isFinite(v)) return String(v);
    if (a < 1e-9) return '0';
    if (a >= 1e6 || a < 1e-3) return v.toExponential(2);
    if (a >= 1000) return v.toFixed(0);
    if (a >= 100) return v.toFixed(1);
    if (a >= 1) return v.toFixed(2);
    return v.toFixed(3);
  }
  function shortSig(n) { const c = n.indexOf(':'); return c >= 0 ? n.slice(c + 1) : n; }
  function lastValue(id) {
    const slash = id.indexOf('/');
    const st = panel.data[id.slice(0, slash)];
    if (!st || !st.rows.length) return null;
    const col = st.names.indexOf(id.slice(slash + 1));
    return col < 0 ? null : st.rows[st.rows.length - 1][col + 1];
  }

  // ---- 再生の操作（▶ プレイ / ⏸ ポーズ）--------------------------------------------
  // サーバーの pause は「切り替え」なので、今の状態（/stats の paused）を見てから送る。
  // 押した直後は手元の写しも書き換える（次の /stats を待たずにボタンが変わる）。
  function panelSim() { return !!sceneData && sceneData.mode === 'simulate'; }
  function panelPaused() { return !!(panel.stats && panel.stats.paused); }
  function panelPlay() {
    if (!panelSim()) {
      setMode('simulate');  // サーバーはシミュレートに入るときに一時停止も解く
      if (panel.stats) panel.stats.paused = false;
    } else if (panelPaused()) {
      send('pause');
      panel.stats.paused = false;
    }
  }
  function panelPause() {
    if (panelSim() && !panelPaused()) {
      send('pause');
      if (panel.stats) panel.stats.paused = true;
    }
  }
  async function panelPollStats() {
    const now = performance.now();
    if (panel.statsBusy || now - panel.statsAt < 400) return;
    panel.statsBusy = true;
    panel.statsAt = now;
    try {
      const r = await fetch('stats');
      if (r.ok) panel.stats = await r.json();
    } catch (e) { /* 次のティックで */ }
    panel.statsBusy = false;
  }

  // ---- 見出し -----------------------------------------------------------------
  function panelRenderHead() {
    const d = panel.win.document;
    const sim = panelSim();
    const paused = sim && panelPaused();
    const scale = (panel.stats && panel.stats.timeScale) || 1;
    const turbo = !!(panel.stats && (panel.stats.turbo || panel.stats.runUntil >= 0));
    // エディタの無い起動（Window モード）は ■ ストップ（エディタへ戻る）を出さない。
    const hasEditor = !sceneData || sceneData.editorEnabled !== false;
    d.getElementById('scn').textContent = (sceneData && sceneData.sceneFile) || '(無題のシーン)';
    const st = d.getElementById('state');
    st.textContent = !sim ? '■ エディタ（停止中）'
      : paused ? '⏸ 一時停止中'
      : '● シミュレート中' + (turbo ? '（最速）' : Math.abs(scale - 1) > 0.001 ? '（' + panelSpeedLabel(scale) + '）' : '');
    st.classList.toggle('run', sim && !paused);
    st.classList.toggle('pause', paused);
    d.getElementById('bPlay').disabled = sim && !paused;
    d.getElementById('bPause').disabled = !sim || paused;
    d.getElementById('bStop').hidden = !hasEditor;
    d.getElementById('bStop').disabled = !sim;
    d.getElementById('bReset').disabled = !sim;
    const spd = d.getElementById('speed');
    if (d.activeElement !== spd && panel.stats && panel.stats.turbo) {
      spd.value = 'max';
    } else if (d.activeElement !== spd) {
      let opt = Array.from(spd.options).find((o) => o.value !== 'max' && Math.abs(+o.value - scale) < 1e-6);
      if (!opt) {  // 選択肢に無い値（AI や /input で入れた値）もそのまま見せる
        spd.querySelectorAll('option.custom').forEach((o) => o.remove());
        opt = d.createElement('option');
        opt.className = 'custom';
        opt.value = String(scale);
        opt.textContent = panelSpeedLabel(scale);
        spd.appendChild(opt);
      }
      spd.value = opt.value;
    }
    // 編集はエディタモード × エディタカメラのページだけ（サーバーも edit.* を
    // エディタカメラのページ以外から受けない）。シミュレートに入ったら抜ける。
    if (panel.edit && !panelCanEdit()) {
      panel.edit = false;
      panel.editing = -1;
      panel.paramsKey = panel.chartsKey = panel.ctlKey = '';
    }
    const be = d.getElementById('bEdit');
    be.hidden = !panelCanEdit();
    be.textContent = panel.edit ? '✓ 編集を終える' : '✎ 編集';
    be.classList.toggle('on', panel.edit);
    d.getElementById('bSave').hidden = !panelEditing();
    d.getElementById('bAddChart').hidden = !panelEditing();
  }
  function panelCanEdit() {
    return !panel.standalone && isEditorCam() && !!sceneData && sceneData.mode !== 'simulate';
  }
  function panelEditing() { return panel.edit && panelCanEdit(); }
  async function panelSave() {
    let name = (sceneData && sceneData.sceneFile) || '';
    if (!name) {
      name = await uiPrompt('シーンの名前（英数字と _ -）', 'my_scene',
                            { win: panel.win, title: 'シーンの保存' });
      if (!name) return;
    }
    send('edit.save', { name: name.trim() });
  }

  // ---- 制御器 -------------------------------------------------------------------
  // 有効と周期はエディタカメラのページならいつでも（シミュレート中も）変えられる
  // （edit.control.set。サーバーも同じ判定）。付け外しと新しい計算式は制御盤の
  // 「✎ 編集」の中だけ（パラメータ・グラフの追加と同じ = 盤の構成を変える操作）。
  // 🧮（ノードエディタ）・📈（スコープ）・📝（数式エディタ）は元のページに開く。
  function panelToMain(fn) {
    fn();
    try { window.focus(); } catch (e) { /* 前面に出せない環境もある */ }
  }
  function panelRenderControllers() {
    const d = panel.win.document;
    const box = d.getElementById('ctls');
    const ctl = controllers();
    const here = isEditorCam();
    const editing = panelEditing();
    const run = (controlRun().controllers || []).map((c) =>
      [c.formula, c.ok, c.errors, c.warnings, c.failures]);
    const free = formulaAssets().map((f) => f.name).filter((n) => !isControllerFormula(n));
    const key = JSON.stringify([ctl, run, here, editing, free]);
    if (box.contains(d.activeElement) && d.activeElement.matches('input, select')) {
      panelUpdateControllerCounts(box);
      return;  // 打っている途中の周期・選びかけの計算式は組み直さない
    }
    if (key === panel.ctlKey) { panelUpdateControllerCounts(box); return; }
    panel.ctlKey = key;
    box.innerHTML = '';
    if (!ctl.length && !editing) {
      box.innerHTML = '<div class="hint">制御器はありません（エディタモードで「✎ 編集」から' +
                      '付けるか、Assets パネルの 🧮 タイルを右クリック →「▶ 制御器にする」）。</div>';
    }
    for (const c of ctl) {
      const r = controlRunOf(c.formula);
      const card = d.createElement('div');
      card.className = 'ccard' + (c.enabled ? '' : ' off');
      card.dataset.f = c.formula;
      card.innerHTML = '<div class="top"><input type="checkbox" class="en" ' +
        'title="有効（外すと止まる。出力も掛けない）"><span class="nm"></span>' +
        (panel.standalone ? '' :
          '<button class="op" title="ノードエディタで開く（元のページ）">🧮</button>' +
          '<button class="tx" title="数式で編集（元のページ）">📝</button>' +
          '<button class="sc" title="スコープで見る（元のページ）">📈</button>') +
        (editing ? '<button class="rm" title="制御器から外す（計算式は残る）">✕</button>' : '') +
        '</div><div class="sub">周期 <input type="number" class="pe" min="0" max="10" step="0.001" ' +
        'title="実行周期 (s)。0 = 物理の毎ステップ"> s<span class="st"></span></div>';
      const q = (s) => card.querySelector(s);
      q('.nm').textContent = '🧮 ' + c.formula;
      q('.nm').title = c.formula;
      q('.en').checked = !!c.enabled;
      q('.en').disabled = !here;
      q('.pe').value = c.period || 0;
      q('.pe').disabled = !here;
      q('.en').addEventListener('change', () => controlSet(c.formula, { enabled: q('.en').checked }));
      q('.pe').addEventListener('change', () => {
        const v = parseFloat(q('.pe').value);
        if (isFinite(v) && v >= 0) controlSet(c.formula, { period: v });
      });
      if (!panel.standalone) {
        q('.op').addEventListener('click', () => panelToMain(() => openFormulaAsset(c.formula)));
        q('.tx').addEventListener('click', () => panelToMain(() => openFormulaText(c.formula)));
        q('.sc').addEventListener('click', () => panelToMain(() => openScope(c.formula)));
      }
      if (editing) {
        q('.rm').addEventListener('click', async () => {
          if (!(await uiConfirm('制御器「' + c.formula + '」を外します（計算式は残ります）。',
                                { win: panel.win, title: '制御器を外す', ok: '外す', danger: true }))) return;
          controlRemove(c.formula);
        });
      }
      for (const [list, cls] of [[r && r.errors, 'msgs err'], [r && r.warnings, 'msgs']]) {
        if (!list || !list.length) continue;
        const m = d.createElement('div');
        m.className = cls;
        m.textContent = list.join('\n');
        card.appendChild(m);
      }
      box.appendChild(card);
    }
    if (editing) {
      const add = d.createElement('div');
      add.className = 'ccard add';
      add.innerHTML = '<h3>＋ 制御器を付ける</h3><div class="row"><select class="pk"></select>' +
        '<button class="ok" title="この計算式をシミュレート中に回す">▶ 制御器にする</button></div>' +
        '<div class="row"><button class="nw" title="雛形（PID・一次遅れ・質量ばね・信号発生器など）' +
        'から計算式を作り、制御器にする">＋ 新しい計算式…</button>' +
        '<button class="tx" title="数式のテキストを書いて計算式を作る（元のページ）">📝 数式で書く</button></div>';
      const pk = add.querySelector('.pk');
      for (const n of free) {
        const o = d.createElement('option');
        o.value = n;
        o.textContent = '🧮 ' + n;
        pk.appendChild(o);
      }
      if (!free.length) {
        const o = d.createElement('option');
        o.value = '';
        o.textContent = '（制御器になっていない計算式はありません）';
        pk.appendChild(o);
      }
      add.querySelector('.ok').disabled = !free.length;
      add.querySelector('.ok').addEventListener('click', () => { if (pk.value) controlAdd(pk.value, 0); });
      add.querySelector('.nw').addEventListener('click', () => newFormulaAsset(panel.win));
      add.querySelector('.tx').addEventListener('click',
                                                () => panelToMain(() => openFormulaText('', true)));
      box.appendChild(add);
    }
    panelUpdateControllerCounts(box);
  }
  // 状態（評価回数）は 120 ms ごとに変わるので、組み直さずに文字だけ直す。
  function panelUpdateControllerCounts(box) {
    for (const card of box.querySelectorAll('.ccard[data-f]')) {
      const r = controlRunOf(card.dataset.f);
      const st = card.querySelector('.st');
      if (!r) { st.textContent = '停止中'; st.className = 'st'; continue; }
      if (!r.ok) { st.textContent = 'エラー'; st.className = 'st err'; continue; }
      st.className = 'st';
      st.textContent = (r.execs || 0) + ' 回' + (r.failures ? ' / 失敗 ' + r.failures : '');
      st.title = '評価回数（このシミュレート）';
    }
  }

  // ---- パラメータ -------------------------------------------------------------
  function panelRenderParams() {
    const d = panel.win.document;
    const box = d.getElementById('params');
    const params = controlParams();
    const editing = panelEditing();
    const key = JSON.stringify([params.map((p) => [p.name, p.min, p.max, p.step, p.label, p.options]),
                                editing]);
    // 構造が同じなら値だけ直す（触っている欄は触らない）。
    if (key === panel.paramsKey || (editing && box.contains(d.activeElement) &&
                                     d.activeElement.closest('.pedit, .add'))) {
      for (const p of params) {
        const el = box.querySelector('[data-p="' + p.name + '"]');
        if (!el || el.contains(d.activeElement)) continue;
        if (paramOptions(p).length) {
          const cur = Math.round(p.value);
          el.querySelectorAll('.seg button').forEach((b, i) => b.classList.toggle('on', i === cur));
          continue;
        }
        const inp = el.querySelector('input');
        if (paramIsSwitch(p)) inp.checked = p.value >= 0.5;
        else { inp.value = p.value; el.querySelector('.val').textContent = fmtParam(p.value, p.name); }
      }
      return;
    }
    panel.paramsKey = key;
    box.innerHTML = '';
    box.classList.toggle('editing', editing);
    if (!params.length && !editing) {
      box.innerHTML = '<div class="hint">パラメータはありません（エディタモードで「✎ 編集」から' +
                      '足せます）。</div>';
      return;
    }
    for (const p of params) {
      const card = d.createElement('div');
      card.className = 'pcard';
      card.dataset.p = p.name;
      const label = p.label || p.name;
      const opts = paramOptions(p);
      if (opts.length) {
        // 選択肢: 切り替えボタン（押したものが光る）。値は項目の番号。
        card.innerHTML = '<div class="top"><span class="lbl"></span></div><span class="nm"></span>' +
                         '<div class="seg"></div>';
        const seg = card.querySelector('.seg');
        const cur = Math.round(p.value);
        opts.forEach((o, i) => {
          const b = d.createElement('button');
          b.textContent = o;
          b.title = 'param:' + p.name + ' = ' + i;
          if (i === cur) b.classList.add('on');
          b.addEventListener('click', () => {
            seg.querySelectorAll('button').forEach((x) => x.classList.toggle('on', x === b));
            paramInput(p.name, i, true);
          });
          seg.appendChild(b);
        });
      } else if (paramIsSwitch(p)) {
        card.innerHTML = '<div class="top"><span class="lbl"></span></div><span class="nm"></span>' +
          '<label class="sw"><input type="checkbox"><span class="knob"></span><span class="st"></span></label>';
        const inp = card.querySelector('input');
        inp.checked = p.value >= 0.5;
        const showState = () => { card.querySelector('.st').textContent = inp.checked ? 'オン' : 'オフ'; };
        showState();
        inp.addEventListener('change', () => { showState(); paramInput(p.name, inp.checked ? 1 : 0, true); });
      } else {
        card.innerHTML = '<div class="top"><span class="lbl"></span>' +
          '<span class="val"></span></div><span class="nm"></span><input type="range"><div class="rng"><span></span><span></span></div>';
        const inp = card.querySelector('input');
        inp.min = p.min; inp.max = p.max; inp.step = paramStep(p); inp.value = p.value;
        const val = card.querySelector('.val');
        val.textContent = fmtParam(p.value, p.name);
        const rng = card.querySelectorAll('.rng span');
        rng[0].textContent = fmtParam(p.min, p.name);
        rng[1].textContent = fmtParam(p.max, p.name);
        inp.addEventListener('input', () => {
          val.textContent = fmtParam(parseFloat(inp.value), p.name);
          paramInput(p.name, inp.value);
        });
        inp.addEventListener('change', () => paramInput(p.name, inp.value, true));
      }
      card.querySelector('.lbl').textContent = label;
      card.querySelector('.nm').textContent = 'param:' + p.name;
      if (editing) card.appendChild(panelParamEditor(d, p));
      box.appendChild(card);
    }
    if (editing) box.appendChild(panelParamAddCard(d));
  }

  // 編集モードのカードの下半分: 表示名・範囲・刻み・スイッチ・並び・削除。
  // 欄を離れた（change）ときに送る = 打っている途中の値は送らない。
  function panelParamEditor(d, p) {
    const ed = d.createElement('div');
    ed.className = 'pedit';
    ed.innerHTML =
      '<div class="row">表示名 <input type="text" class="el" placeholder="（名前のまま）"></div>' +
      '<div class="row">範囲 <input type="number" class="emin"> 〜 <input type="number" class="emax"></div>' +
      '<div class="row">刻み <input type="number" class="estep" min="0" title="0 = 自動（範囲の約 1/200）">' +
      '<label><input type="checkbox" class="esw"> スイッチ（オン / オフ）</label></div>' +
      '<div class="row">選択肢 <input type="text" class="eopt" placeholder="A|B|C（| 区切り。空 = 数値）"></div>' +
      '<div class="row"><span class="sp"></span><button class="ml" title="前へ">◀</button>' +
      '<button class="mr" title="後ろへ">▶</button><button class="del" title="削除">✕ 削除</button></div>';
    const q = (c) => ed.querySelector(c);
    q('.el').value = p.label || '';
    q('.emin').value = p.min;
    q('.emax').value = p.max;
    q('.estep').value = p.step || 0;
    const sw = paramIsSwitch(p);
    const hasOpt = paramOptions(p).length > 0;
    q('.esw').checked = sw;
    q('.esw').disabled = hasOpt;
    q('.eopt').value = p.options || '';
    for (const c of ['.emin', '.emax', '.estep']) q(c).disabled = sw || hasOpt;
    q('.eopt').addEventListener('change', () => set({ options: q('.eopt').value.trim() }));
    const set = (patch) => send('edit.param.set', Object.assign({ name: p.name }, patch));
    q('.el').addEventListener('change', () => set({ label: q('.el').value }));
    q('.emin').addEventListener('change', () => {
      const v = parseFloat(q('.emin').value); if (isFinite(v)) set({ min: v });
    });
    q('.emax').addEventListener('change', () => {
      const v = parseFloat(q('.emax').value); if (isFinite(v)) set({ max: v });
    });
    q('.estep').addEventListener('change', () => {
      const v = parseFloat(q('.estep').value); if (isFinite(v) && v >= 0) set({ step: v });
    });
    q('.esw').addEventListener('change', () => {
      if (q('.esw').checked) set({ min: 0, max: 1, step: 1, value: p.value >= 0.5 ? 1 : 0 });
      else set({ step: 0 });
    });
    q('.ml').addEventListener('click', () => set({ move: -1 }));
    q('.mr').addEventListener('click', () => set({ move: 1 }));
    q('.del').addEventListener('click', async () => {
      if (!(await uiConfirm('パラメータ「' + (p.label || p.name) + '」を削除します。式の param:' +
                            p.name + ' は 0 を読むようになります。',
                            { win: panel.win, title: 'パラメータの削除', ok: '削除', danger: true }))) return;
      send('edit.param.remove', { name: p.name });
    });
    return ed;
  }
  // 編集モードの末尾のカード: 新しいパラメータ。
  function panelParamAddCard(d) {
    const card = d.createElement('div');
    card.className = 'pcard add';
    card.innerHTML = '<h3>＋ パラメータを追加</h3><div class="pedit" style="border:0;margin:0;padding:0">' +
      '<div class="row">名前 <input type="text" class="an" placeholder="英数字と _（式からは param:名前）"></div>' +
      '<div class="row">表示名 <input type="text" class="al" placeholder="（省略可）"></div>' +
      '<div class="row">範囲 <input type="number" class="amin" value="0"> 〜 ' +
      '<input type="number" class="amax" value="1"></div>' +
      '<div class="row"><label><input type="checkbox" class="asw"> スイッチ（オン / オフ）</label>' +
      '<span class="sp"></span><button class="ok">追加</button></div></div>';
    const q = (c) => card.querySelector(c);
    q('.asw').addEventListener('change', () => {
      q('.amin').disabled = q('.amax').disabled = q('.asw').checked;
    });
    q('.ok').addEventListener('click', () => {
      const name = q('.an').value.trim();
      if (!/^[A-Za-z0-9_-]+$/.test(name)) {
        uiAlert('名前は英数字と _ - で付けてください（式からは param:名前 で読みます）。', { win: panel.win });
        return;
      }
      if (controlParams().some((p) => p.name === name)) {
        uiAlert('同じ名前のパラメータがあります: ' + name, { win: panel.win });
        return;
      }
      const msg = { name: name, label: q('.al').value };
      if (q('.asw').checked) Object.assign(msg, { min: 0, max: 1, step: 1, value: 0 });
      else {
        const lo = parseFloat(q('.amin').value), hi = parseFloat(q('.amax').value);
        if (!isFinite(lo) || !isFinite(hi)) return;
        Object.assign(msg, { min: lo, max: hi, value: lo });
      }
      send('edit.param.add', msg);
      q('.an').value = ''; q('.al').value = '';
      panel.win.document.activeElement.blur();
    });
    return card;
  }

  // ---- 表（CSV）------------------------------------------------------------------
  // 使う CSV を、assets/ にあるものから選ぶか、この PC のファイルを送って替える。サーバーが
  // 中身を確かめ（読めるか・式の使う列があるか）、だめなら理由を返して今の表のまま。
  function panelTables() {
    return (sceneData && sceneData.formulas && sceneData.formulas.tables) || [];
  }
  function panelCanUpload() {
    return !sceneData || sceneData.editorEnabled === false || (!panel.standalone && isEditorCam());
  }
  async function panelUploadTable(name, file) {
    panel.tableNote[name] = { text: file.name + ' を読み込んでいます…' };
    panel.tablesKey = '';
    let note;
    try {
      const r = await fetch('table?name=' + encodeURIComponent(name) +
                            '&file=' + encodeURIComponent(file.name),
                            { method: 'POST', headers: { 'Content-Type': 'application/octet-stream' },
                              body: file });
      const d = await r.json().catch(() => ({}));
      note = r.ok && d.ok ? { text: file.name + ' を読み込みました' }
        : { err: true, text: file.name + ': ' + (d.error || '読み込めません（HTTP ' + r.status + '）') };
    } catch (e) {
      note = { err: true, text: file.name + ': 送信に失敗しました' };
    }
    panel.tableNote[name] = note;
    panel.tablesKey = '';
  }
  function panelRenderTables() {
    const d = panel.win.document;
    const box = d.getElementById('tables');
    const tables = panelTables();
    const files = (sceneData && sceneData.formulas && sceneData.formulas.tableFiles) || [];
    const loaded = (sceneData && sceneData.control && sceneData.control.tables) || [];
    d.getElementById('secTables').hidden = !tables.length;
    const canUp = panelCanUpload();
    const key = JSON.stringify([tables, files, canUp, panel.tableNote, loaded.map((t) =>
      [t.name, t.file, t.rows, t.duration, t.rate, t.columns, t.error, t.warnings])]);
    if (key === panel.tablesKey) return;
    if (box.contains(d.activeElement) && d.activeElement.matches('select')) return;  // 選びかけ
    panel.tablesKey = key;
    box.innerHTML = '';
    for (const t of tables) {
      const card = d.createElement('div');
      card.className = 'pcard tcard';
      card.innerHTML = '<div class="top"><span class="lbl"></span></div>' +
        '<div class="row"><select title="assets/ の下にある CSV から選ぶ"></select>' +
        (canUp ? '<button title="この PC の CSV を選んで読み込む（ここへドロップしてもよい）">' +
                 '📂 CSV を選ぶ…</button><input type="file" accept=".csv,.tsv,.txt" hidden>' : '') +
        '</div><div class="info"></div><div class="note"></div>';
      const q = (s) => card.querySelector(s);
      q('.lbl').textContent = 'table:' + t.name;
      const sel = q('select');
      for (const f of files.includes(t.file) ? files : [t.file].concat(files)) {
        const o = d.createElement('option');
        o.value = f;
        o.textContent = f || '（なし）';
        sel.appendChild(o);
      }
      sel.value = t.file;
      sel.addEventListener('change', () => {
        const f = sel.value;
        sel.blur();  // 選び終わり = 次の更新で今の状態に組み直す
        panel.tableNote[t.name] = null;
        send('edit.table.set', { name: t.name, file: f }).then(() => {
          // 断られたら（列が足りないなど）ファイルは変わらない。理由はステータスにある。
          setTimeout(() => {
            const now = panelTables().find((x) => x.name === t.name);
            if (now && now.file !== f) {
              panel.tableNote[t.name] = { err: true, text: (sceneData && sceneData.status) || (f + ' は使えません') };
            }
            panel.tablesKey = '';
          }, 1200);
        });
      });
      const hit = loaded.find((x) => x.name === t.name);
      const info = q('.info');
      if (hit && hit.error) {
        info.textContent = '読めません: ' + hit.error;
        info.classList.add('err');
      } else if (hit) {
        info.textContent = hit.duration.toFixed(1) + ' 秒・' + (+hit.rate.toFixed(3)) + ' Hz・' +
          hit.rows + ' 行・列 ' + (hit.columns || []).join(' ');
        info.title = (hit.warnings || []).join('\n');
      }
      const note = panel.tableNote[t.name];
      q('.note').textContent = note ? note.text : '';
      q('.note').classList.toggle('err', !!(note && note.err));
      if (canUp) {
        const inp = q('input');
        q('button').addEventListener('click', () => inp.click());
        inp.addEventListener('change', () => { if (inp.files[0]) panelUploadTable(t.name, inp.files[0]); });
        card.addEventListener('dragover', (e) => { e.preventDefault(); card.classList.add('drop'); });
        card.addEventListener('dragleave', () => card.classList.remove('drop'));
        card.addEventListener('drop', (e) => {
          e.preventDefault();
          card.classList.remove('drop');
          if (e.dataTransfer.files[0]) panelUploadTable(t.name, e.dataTransfer.files[0]);
        });
      }
      box.appendChild(card);
    }
  }

  // ---- メーター（scope: の現在値）----------------------------------------------
  function panelRenderMeters() {
    const d = panel.win.document;
    const box = d.getElementById('meters');
    const ids = [];
    for (const f of Object.keys(panel.data)) {
      for (const n of panel.data[f].names) if (n.startsWith('scope:')) ids.push(f + '/' + n);
    }
    const key = ids.join('|');
    if (key !== panel.metersKey) {
      panel.metersKey = key;
      panel.meterEls = {};
      box.innerHTML = ids.length ? '' : '<div class="hint">シミュレートすると、制御器の ' +
                                        'scope: の値がここに出ます。</div>';
      for (const id of ids) {
        const m = d.createElement('div');
        m.className = 'meter';
        const slash = id.indexOf('/');
        m.innerHTML = '<div class="nm"></div><div class="v">-</div><div class="f"></div>';
        m.querySelector('.nm').textContent = shortSig(id.slice(slash + 1));
        m.querySelector('.f').textContent = id.slice(0, slash);
        box.appendChild(m);
        panel.meterEls[id] = m.querySelector('.v');
      }
    }
    for (const id of ids) {
      const v = lastValue(id);
      panel.meterEls[id].textContent = v === null ? '-' : panelNum(v);
    }
  }

  // ---- 変数（var:）の現在値 ----------------------------------------------------
  // サーバーの /scene の control.vars（0.2 秒ごとに更新）。シミュレートの開始・
  // Reset で空に戻る。
  function panelRenderVars() {
    const d = panel.win.document;
    const box = d.getElementById('vars');
    const vars = (sceneData && sceneData.control && sceneData.control.vars) || {};
    const names = Object.keys(vars).sort();
    const key = names.join('|');
    if (key !== panel.varsKey) {
      panel.varsKey = key;
      panel.varEls = {};
      box.innerHTML = names.length ? '' : '<div class="hint">計算式が var:名前 に書くと、' +
        'ここに値が出ます（ノードエディタの右クリック →「📦 変数に書く」）。</div>';
      for (const n of names) {
        const m = d.createElement('div');
        m.className = 'meter';
        m.innerHTML = '<div class="nm"></div><div class="v">-</div><div class="f">var</div>';
        m.querySelector('.nm').textContent = n;
        box.appendChild(m);
        panel.varEls[n] = m.querySelector('.v');
      }
    }
    for (const n of names) panel.varEls[n].textContent = panelNum(vars[n]);
  }

  // ---- メッセージ（OnMessage）-----------------------------------------------------
  // イベントアセットの onMessage ノードが受ける名前をボタンにする。未配置のアセットも対象。
  // 名前の指定がないノードはどの名前でも受けるので、名前を入力して送る欄も出す。
  function panelMessageNames() {
    const names = new Set();
    let any = false;
    const assets = (sceneData && sceneData.events && sceneData.events.assets) || [];
    for (const a of assets) {
      for (const n of a.nodes || []) {
        if (n.kind !== 'onMessage') continue;
        if (n.element) names.add(n.element);
        else any = true;
      }
    }
    return { names: Array.from(names).sort(), any: any };
  }
  function panelRenderMessages() {
    const d = panel.win.document;
    const sec = d.getElementById('secMsg');
    const box = d.getElementById('msgs');
    const m = panelMessageNames();
    const sim = panelSim();
    sec.hidden = !m.names.length && !m.any;
    const key = JSON.stringify([m, sim]);
    if (key === panel.msgKey) return;
    if (box.contains(d.activeElement) && d.activeElement.matches('input')) return;
    panel.msgKey = key;
    box.innerHTML = '';
    const sendMsg = (name) => {
      if (!/^[A-Za-z0-9_-]+$/.test(name)) {
        uiAlert('メッセージの名前は英数字と _ - で書いてください。', { win: panel.win });
        return;
      }
      send('event.send', { name: name });
    };
    for (const name of m.names) {
      const b = d.createElement('button');
      b.textContent = name;
      b.title = sim ? 'メッセージ「' + name + '」を送る' : 'シミュレート中だけ送れます';
      b.disabled = !sim;
      b.addEventListener('click', () => sendMsg(name));
      box.appendChild(b);
    }
    if (m.any) {
      const inp = d.createElement('input');
      inp.type = 'text';
      inp.maxLength = 64;
      inp.placeholder = '名前（英数字と _ -）';
      const b = d.createElement('button');
      b.textContent = '送る';
      b.disabled = !sim;
      const go = () => { if (inp.value.trim()) sendMsg(inp.value.trim()); };
      b.addEventListener('click', go);
      inp.addEventListener('keydown', (e) => { if (e.key === 'Enter') go(); });
      box.append(inp, b);
    }
  }

  // ---- グラフ -------------------------------------------------------------------
  async function panelAddChart() {
    const title = await uiPrompt('グラフの名前', 'グラフ', { win: panel.win, title: 'グラフの追加' });
    if (title === null) return;
    panel.editing = panelCharts().length;  // 届いたら編集を開く
    send('edit.chart.add', { title: title, signals: [], span: 10 });
  }
  function panelRenderCharts() {
    const d = panel.win.document;
    const box = d.getElementById('charts');
    const charts = panelCharts();
    const here = panelEditing();
    const editing = d.querySelector('.edit');
    if (editing && editing.contains(d.activeElement)) return;  // 編集の入力中は組み直さない
    const key = JSON.stringify([charts, here, panel.editing,
                                panel.editing >= 0 ? panelSignalChoices() : 0]);
    if (key === panel.chartsKey) return;
    panel.chartsKey = key;
    box.innerHTML = '';
    panel.chartEls = [];
    if (!charts.length) {
      box.innerHTML = '<div class="hint">グラフはありません' +
                      (here ? '（「＋ グラフ」で追加。シーンと一緒に保存されます）。' : '。') + '</div>';
    }
    charts.forEach((c, i) => {
      const card = d.createElement('div');
      card.className = 'chart';
      card.innerHTML = '<div class="head"><span class="t"></span>' +
        (here ? '<button data-a="left" title="前へ">◀</button><button data-a="right" title="後ろへ">▶</button>' +
                '<button data-a="edit" title="信号・表示幅を編集">⚙</button>' +
                '<button data-a="del" title="グラフを削除">✕</button>' : '') +
        '</div><canvas></canvas><div class="lg"></div>';
      card.querySelector('.t').textContent = (c.title || 'グラフ') +
        (c.span > 0 ? '  （' + c.span + ' s）' : '  （全部）');
      const act = (a, fn) => { const b = card.querySelector('[data-a="' + a + '"]'); if (b) b.addEventListener('click', fn); };
      act('left', () => send('edit.chart.set', { index: i, move: -1 }));
      act('right', () => send('edit.chart.set', { index: i, move: 1 }));
      act('edit', () => { panel.editing = panel.editing === i ? -1 : i; panel.chartsKey = ''; });
      act('del', async () => {
        if (!(await uiConfirm('グラフ「' + (c.title || '') + '」を削除します。',
                              { win: panel.win, title: 'グラフの削除', ok: '削除', danger: true }))) return;
        if (panel.editing === i) panel.editing = -1;
        send('edit.chart.remove', { index: i });
      });
      const lg = card.querySelector('.lg');
      const vals = [];
      (c.signals || []).forEach((id, k) => {
        const it = d.createElement('span');
        it.innerHTML = '<span class="c"></span><span class="n"></span><b></b>';
        it.querySelector('.c').style.background = PANEL_COLORS[k % PANEL_COLORS.length];
        it.querySelector('.n').textContent = shortSig(id.slice(id.indexOf('/') + 1));
        it.title = id;
        lg.appendChild(it);
        vals.push(it.querySelector('b'));
      });
      if (!(c.signals || []).length) lg.innerHTML = '<span class="hint">信号がありません（⚙ で選ぶ）</span>';
      if (here && panel.editing === i) card.appendChild(panelChartEditor(d, c, i));
      box.appendChild(card);
      panel.chartEls.push({ canvas: card.querySelector('canvas'), chart: c, vals: vals });
    });
    panel.dirty = true;
  }
  function panelChartEditor(d, c, i) {
    const ed = d.createElement('div');
    ed.className = 'edit';
    ed.innerHTML = '<div class="row">名前 <input type="text" class="et"> 表示幅 ' +
      '<input type="number" class="es" min="0" step="0.1" title="秒。0 = 記録の全部"> s</div>' +
      '<div class="sigs"></div><div class="row"><button class="ok">適用</button>' +
      '<button class="no">閉じる</button></div>';
    ed.querySelector('.et').value = c.title || '';
    ed.querySelector('.es').value = c.span;
    const sigs = ed.querySelector('.sigs');
    const choices = panelSignalChoices();
    const fs = Object.keys(choices);
    if (!fs.length) sigs.innerHTML = '<div class="hint">制御器がありません。</div>';
    for (const f of fs) {
      const g = d.createElement('div');
      g.className = 'grp';
      g.innerHTML = '<div class="g"></div>';
      g.querySelector('.g').textContent = '🧮 ' + f;
      for (const n of choices[f]) {
        const id = f + '/' + n;
        const l = d.createElement('label');
        l.innerHTML = '<input type="checkbox"><span></span>';
        l.querySelector('input').checked = (c.signals || []).includes(id);
        l.querySelector('input').dataset.id = id;
        l.querySelector('span').textContent = n;
        g.appendChild(l);
      }
      sigs.appendChild(g);
    }
    ed.querySelector('.ok').addEventListener('click', () => {
      const picked = [];
      // 選んだ順ではなく、今の並び（既にある信号の順）+ 新しく足した物の順にする。
      for (const id of c.signals || []) {
        const box = sigs.querySelector('input[data-id="' + id + '"]');
        if (box && box.checked) picked.push(id);
      }
      for (const box of sigs.querySelectorAll('input:checked')) {
        if (!picked.includes(box.dataset.id)) picked.push(box.dataset.id);
      }
      send('edit.chart.set', {
        index: i, title: ed.querySelector('.et').value, signals: picked,
        span: parseFloat(ed.querySelector('.es').value) || 0,
      });
      panel.editing = -1;
      panel.chartsKey = '';
    });
    ed.querySelector('.no').addEventListener('click', () => { panel.editing = -1; panel.chartsKey = ''; });
    return ed;
  }

  function panelPaint() {
    for (const ce of panel.chartEls) panelPaintChart(ce);
  }
  function panelPaintChart(ce) {
    const cv = ce.canvas;
    const w = cv.clientWidth, h = cv.clientHeight;
    if (w <= 0 || h <= 0) return;
    const dpr = panel.win.devicePixelRatio || 1;
    if (cv.width !== Math.round(w * dpr) || cv.height !== Math.round(h * dpr)) {
      cv.width = Math.round(w * dpr);
      cv.height = Math.round(h * dpr);
    }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, w, h);
    g.fillStyle = '#12151a';
    g.fillRect(0, 0, w, h);
    const c = ce.chart;
    const sig = (c.signals || []).map((id, k) => {
      const slash = id.indexOf('/');
      const st = panel.data[id.slice(0, slash)];
      const col = st ? st.names.indexOf(id.slice(slash + 1)) : -1;
      return { st: st, col: col < 0 ? -1 : col + 1, color: PANEL_COLORS[k % PANEL_COLORS.length], k: k };
    }).filter((s) => s.st && s.col > 0 && s.st.rows.length);
    // 凡例の現在値
    (c.signals || []).forEach((id, k) => {
      const v = lastValue(id);
      if (ce.vals[k]) ce.vals[k].textContent = v === null ? '' : panelNum(v);
    });
    g.font = '11px system-ui, sans-serif';
    if (!sig.length) {
      g.fillStyle = '#6f7884';
      g.fillText('記録なし（シミュレートすると出ます）', 10, 18);
      return;
    }
    let tEnd = -Infinity, tFirst = Infinity;
    for (const s of sig) {
      tEnd = Math.max(tEnd, s.st.rows[s.st.rows.length - 1][0]);
      tFirst = Math.min(tFirst, s.st.rows[0][0]);
    }
    const span = c.span > 0 ? c.span : Math.max(1e-3, tEnd - tFirst);
    const t0 = tEnd - span;
    const L = 46, R = 8, T = 8, B = 18;
    const pw = w - L - R, ph = h - T - B;
    // 画素の列ごとの min / max（間引き）と縦軸の範囲。
    let lo = Infinity, hi = -Infinity;
    const cols = sig.map((s) => {
      const mn = new Float64Array(pw).fill(Infinity), mx = new Float64Array(pw).fill(-Infinity);
      const rows = s.st.rows;
      for (let i = lowerBound(rows, t0); i < rows.length; ++i) {
        const v = rows[i][s.col];
        if (!isFinite(v)) continue;
        const x = Math.min(pw - 1, Math.max(0, Math.floor((rows[i][0] - t0) / span * pw)));
        if (v < mn[x]) mn[x] = v;
        if (v > mx[x]) mx[x] = v;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
      }
      return { mn: mn, mx: mx, color: s.color };
    });
    if (!isFinite(lo)) { lo = 0; hi = 1; }
    if (hi - lo < 1e-9) { lo -= 1; hi += 1; }
    const pad = (hi - lo) * 0.06;
    lo -= pad; hi += pad;
    const Y = (v) => T + ph - (v - lo) / (hi - lo) * ph;
    // 目盛り
    g.strokeStyle = '#262b33'; g.fillStyle = '#7d8693'; g.lineWidth = 1;
    const ys = niceStep(hi - lo, 5);
    for (let v = Math.ceil(lo / ys) * ys; v <= hi; v += ys) {
      const y = Math.round(Y(v)) + 0.5;
      g.beginPath(); g.moveTo(L, y); g.lineTo(w - R, y); g.stroke();
      g.fillText(fmtNum(Math.abs(v) < ys * 1e-6 ? 0 : +v.toPrecision(6)), 2, y + 4);
    }
    const xs = niceStep(span, 6);
    for (let t = Math.ceil(t0 / xs) * xs; t <= tEnd; t += xs) {
      const x = Math.round(L + (t - t0) / span * pw) + 0.5;
      g.beginPath(); g.moveTo(x, T); g.lineTo(x, T + ph); g.stroke();
      g.fillText(fmtNum(+t.toPrecision(6)) + ' s', x + 2, h - 5);
    }
    // 線（列ごとに min〜max の縦線 + 隣の列への線）
    for (const cl of cols) {
      g.strokeStyle = cl.color; g.lineWidth = 1.4;
      g.beginPath();
      let started = false;
      for (let x = 0; x < pw; ++x) {
        if (!isFinite(cl.mn[x])) continue;
        const px = L + x + 0.5;
        if (!started) { g.moveTo(px, Y(cl.mn[x])); started = true; } else g.lineTo(px, Y(cl.mn[x]));
        if (cl.mx[x] !== cl.mn[x]) g.lineTo(px, Y(cl.mx[x]));
      }
      g.stroke();
    }
  }
