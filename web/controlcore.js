// Charon web UI: 制御器とパラメータの小さな共通部品。DOM に触らないので、Charon の
// ページ（index.html: app.js の後・control.js の前）と、単独の制御盤ページ
// （panel.html: panel-host.js の後）の両方が読む。使うのは呼び手のグローバルの
// sceneData と send だけ。
//
// サーバー側の約束は control.js / panel.js の冒頭を見る。

  // ---- 制御器の一覧（表示は panel.js の制御盤）------------------------------
  function controllers() {
    return (sceneData && sceneData.formulas && sceneData.formulas.controllers) || [];
  }
  function controlRun() {
    return (sceneData && sceneData.control) || {};
  }
  function controlParams() {
    return (sceneData && sceneData.formulas && sceneData.formulas.params) || [];
  }
  function isControllerFormula(name) {
    return controllers().some((c) => c.formula === name);
  }
  function controlRunOf(name) {
    return (controlRun().controllers || []).find((c) => c.formula === name) || null;
  }

  function controlAdd(name, period) {
    if (!name) return;
    send('edit.control.add', { formula: name, period: period || 0 });
  }
  function controlRemove(name) {
    send('edit.control.remove', { formula: name });
  }
  function controlSet(name, patch) {
    send('edit.control.set', Object.assign({ formula: name }, patch));
  }

  // ---- パラメータ（式からは param:<名前>）----------------------------------
  // スライダー（制御盤）の値はシミュレート中でもすぐ効く（サーバーは式を作り直さず、
  // 次の物理ステップから新しい値を読む）。値の変更はどのカメラのページから
  // でもでき、追加・削除・範囲の変更はエディタカメラのページだけ。
  const paramSendAt = {};
  const paramPending = {};
  function paramIsSwitch(p) {
    return !p.options && p.min === 0 && p.max === 1 && p.step === 1;
  }
  // 選択肢（options = "A|B|C"）の項目。無ければ空。
  function paramOptions(p) {
    return p && p.options ? String(p.options).split('|') : [];
  }
  function paramStep(p) {
    if (p.step > 0) return p.step;
    const span = (p.max - p.min) || 1;
    const raw = span / 200;
    const k = Math.pow(10, Math.floor(Math.log10(raw)));
    return [1, 2, 5, 10].map((m) => m * k).find((v) => v >= raw) || raw;
  }
  // 表示の桁はスライダーの刻みに合わせる（0〜1 なら 0.005 刻みで 3 桁、0〜7000 なら整数）。
  function fmtParam(v, name) {
    const p = controlParams().find((x) => x.name === name);
    const step = p ? paramStep(p) : 0.001;
    return v.toFixed(Math.max(0, Math.min(6, -Math.floor(Math.log10(step)))));
  }
  // スライダーの連続入力は 40 ms に 1 回だけ送り、最後の値は必ず送る。
  function paramInput(name, value, final) {
    const v = parseFloat(value);
    if (!isFinite(v)) return;
    const now = performance.now();
    if (final || !paramSendAt[name] || now - paramSendAt[name] > 40) {
      paramSendAt[name] = now;
      clearTimeout(paramPending[name]);
      send('edit.param.set', { name: name, value: v });
    } else {
      clearTimeout(paramPending[name]);
      paramPending[name] = setTimeout(() => paramInput(name, v, true), 45);
    }
  }

  function niceStep(span, count) {
    const raw = span / Math.max(count, 1);
    const p = Math.pow(10, Math.floor(Math.log10(raw)));
    const m = raw / p;
    return (m < 1.5 ? 1 : m < 3.5 ? 2 : m < 7.5 ? 5 : 10) * p;
  }
  function fmtNum(v) {
    const a = Math.abs(v);
    if (a !== 0 && (a < 1e-3 || a >= 1e5)) return v.toExponential(2);
    return String(+v.toFixed(4));
  }
