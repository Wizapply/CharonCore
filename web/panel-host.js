// Charon web UI: 単独の制御盤ページ（panel.html）の土台。Charon のページ（index.html +
// app.js）を開かずに制御盤だけを使うためのもの = Window モード（映像はこのマシンの窓に
// 出て、ブラウザは制御盤だけ）の http://127.0.0.1:<port>/（= /cam0/）がこれ。web モードでも
// /cam<N>/panel.html で開ける。
//
// panel.js / controlcore.js が app.js から借りるグローバル（sceneData・send・setMode・
// isEditorCam・formulaAssets と、元のページに開く関数）をここで用意する。盤の編集
// （パラメータ・グラフの追加など）と元のページに開くボタンは単独のページでは出さない
// （panel.standalone）。
//
// このページにフォーカスがある間は W / S / A / D・Space で運転できる（ブラウザの
// Charon のページと同じ drive コマンド）。

  let sceneData = null;

  function send(cmd, args) {
    const msg = Object.assign({ cmd: cmd }, args || {});
    return fetch('input', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(msg),
    }).catch(() => {});
  }
  function setMode(mode) { send('mode', { mode: mode }); }
  // 単独のページはエディタカメラとして振る舞わない（盤の設計は Charon のページの仕事）。
  function isEditorCam() { return false; }
  function formulaAssets() {
    return (sceneData && sceneData.formulas && sceneData.formulas.assets) || [];
  }
  // 元のページに開く口（単独のページではボタンを出さないので呼ばれない）。
  function openFormulaAsset() {}
  function openFormulaText() {}
  function openScope() {}
  function newFormulaAsset() {}

  // ---- /scene のポーリング ------------------------------------------------------
  let scenePolling = false;
  async function pollScene() {
    if (scenePolling) return;
    scenePolling = true;
    try {
      const r = await fetch('scene');
      if (r.ok) sceneData = await r.json();
    } catch (e) { /* 次の回で */ }
    scenePolling = false;
  }
  setInterval(pollScene, 500);

  // ---- 運転（W / S / A / D・Space）---------------------------------------------
  // 値が変わったときだけ送る（サーバーは最後の値を保つ）。入力欄で打っている間と、
  // シミュレート中でないときは運転しない。ページを離れたら離した値を送る。
  const driveKeys = { w: false, s: false, a: false, d: false, space: false };
  let driveSent = '';
  function driveKeyName(e) {
    if (e.code === 'Space') return 'space';
    const k = (e.key || '').toLowerCase();
    return (k === 'w' || k === 's' || k === 'a' || k === 'd') ? k : '';
  }
  function typingIn(e) {
    const t = e.target;
    return !!t && t.matches && t.matches('input, textarea, select, [contenteditable]');
  }
  function sendDrive(force) {
    const cur = {
      throttle: driveKeys.w ? 1 : 0,
      brake: driveKeys.s ? 1 : 0,
      steer: (driveKeys.a ? 1 : 0) - (driveKeys.d ? 1 : 0),
      handbrake: driveKeys.space ? 1 : 0,
    };
    const key = JSON.stringify(cur);
    if (!force && key === driveSent) return;
    driveSent = key;
    send('drive', cur);
  }
  window.addEventListener('keydown', (e) => {
    const k = driveKeyName(e);
    if (!k || typingIn(e) || e.ctrlKey || e.metaKey || e.altKey) return;
    if (!sceneData || sceneData.mode !== 'simulate') return;
    e.preventDefault();  // Space でボタンを押したりページを流したりしない
    driveKeys[k] = true;
    sendDrive(false);
  });
  // キー（制御器のセンサ key:<名前>）。押した瞬間に 1 回（app.js と同じ）。
  window.addEventListener('keydown', (e) => {
    if (e.repeat || typingIn(e) || e.ctrlKey || e.metaKey || e.altKey) return;
    if (!sceneData || sceneData.mode !== 'simulate') return;
    const k = e.code === 'Space' ? 'space' : String(e.key || '');
    if (!k || ['Shift', 'Control', 'Alt', 'Meta', 'CapsLock', 'Tab'].includes(k)) return;
    if (k === 'space') e.preventDefault();
    send('key', { key: k });
  });
  window.addEventListener('keyup', (e) => {
    const k = driveKeyName(e);
    if (!k || !driveKeys[k]) return;
    driveKeys[k] = false;
    sendDrive(false);
  });
  window.addEventListener('blur', () => {
    let any = false;
    for (const k in driveKeys) { any = any || driveKeys[k]; driveKeys[k] = false; }
    if (any) sendDrive(true);
  });

  // ---- 組み立て -------------------------------------------------------------------
  window.addEventListener('DOMContentLoaded', () => {
    panelMountHere();
    const note = document.createElement('div');
    note.className = 'keys';
    note.innerHTML = 'このページにフォーカスがある間: <b>W / S</b> アクセル / ブレーキ・' +
      '<b>A / D</b> ハンドル・<b>Space</b> ハンドブレーキ（車両のあるシーン）。' +
      'Window モードの映像の窓でも同じキーで運転でき、<b>← → ↑ ↓</b> / ドラッグでカメラ、' +
      '<b>P</b> 一時停止、<b>R</b> 最初から、<b>- / +</b> 速さ、' +
      '<b>O</b> 表（CSV。地震波形など）を選んで読み込む。' +
      'キーはシーンの制御器にも届く（key:&lt;名前&gt;。地震の見本は <b>Space</b> スタート・<b>S</b> ストップ）。';
    document.body.appendChild(note);
    pollScene();
    if (!panel.timer) panel.timer = setInterval(panelTick, 120);
  });
