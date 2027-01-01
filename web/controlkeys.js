// シーンのキー入力（イベントの onKey）。映像ページと単独の制御盤で押し離しを同じように扱う。
function bindControlKeys(enabled, view = window) {
  const doc = view.document;
  const held = new Map();
  let timer = null;
  // 短押しでも HTTP の解放が押下を追い越さないようにする。
  let pending = Promise.resolve();
  function edge(key, down) {
    pending = pending.then(() => send('key', { key, down }, !down, 500));
  }
  function release(code) {
    const key = held.get(code);
    if (!key) return;
    held.delete(code);
    edge(key, false);
    if (!held.size) {
      clearInterval(timer);
      timer = null;
    }
  }
  function releaseAll() {
    for (const code of held.keys()) release(code);
  }
  function refresh() {
    if (view.closed || !enabled() || doc.hidden) return releaseAll();
    for (const key of held.values()) send('key', { key, down: true, refresh: true }, false, 500);
  }
  view.addEventListener('keydown', (e) => {
    if (e.ctrlKey || e.altKey || e.metaKey || !enabled()) return;
    const key = e.code === 'Space' || e.key === ' ' ? 'space' : e.key;
    if (!key || ['Shift', 'Control', 'Alt', 'Meta', 'CapsLock', 'Tab'].includes(key)) return;
    const arrow = key.startsWith('Arrow') && key.slice(5).toLowerCase();
    if (key === 'space' || (arrow && sceneData.events?.assets?.some(a =>
      a.nodes?.some(n => n.kind === 'onKey' && n.element === arrow)))) e.preventDefault();
    const code = e.code || key;
    if (e.repeat || held.has(code)) return;
    held.set(code, key);
    edge(key, true);
    if (!timer) timer = setInterval(refresh, 150);
  });
  // 修飾キーや入力欄の状態が途中で変わっても、解放は必ず受け取る。
  view.addEventListener('keyup', (e) => release(e.code || (e.key === ' ' ? 'space' : e.key)));
  view.addEventListener('blur', releaseAll);
  view.addEventListener('pagehide', releaseAll);
  doc.addEventListener('visibilitychange', () => { if (doc.hidden) releaseAll(); });
}
