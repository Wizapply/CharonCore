// ゲームパッドのいまの状態をサーバーへ送る（イベントの onPad）。運転（app.js）と
// XR の歩行（xr.js）は、これとは別に同じパッドを読む。
// ボタンの名前と並びは src/core/PadState.h（Gamepad API の標準マッピングの番号順）。
const PAD_BUTTONS = ['a', 'b', 'x', 'y', 'lb', 'rb', 'lt', 'rt', 'back', 'start', 'ls', 'rs',
                     'up', 'down', 'left', 'right', 'guide'];
// 画面に出す名前（Xbox / PlayStation）。
const PAD_LABELS = { a: 'A / ×', b: 'B / ○', x: 'X / □', y: 'Y / △', lb: 'LB / L1', rb: 'RB / R1',
                     lt: 'LT / L2', rt: 'RT / R2', back: 'Back / Create', start: 'Start / Options',
                     ls: '左スティック押し込み', rs: '右スティック押し込み', up: '十字 上', down: '十字 下',
                     left: '十字 左', right: '十字 右', guide: 'ガイド' };

// スティックとトリガーの量（押した・離したは無い）。
const PAD_AXES = [['lx', '左スティック 横'], ['ly', '左スティック 縦'], ['rx', '右スティック 横'],
                  ['ry', '右スティック 縦'], ['ltvalue', 'LT / L2 の引き'], ['rtvalue', 'RT / R2 の引き']];
const HAND_AXES = [['stickx', 'スティック 横'], ['sticky', 'スティック 縦'], ['triggervalue', 'トリガーの引き']];

// HMD のコントローラのボタン（イベントの onHand。名前は src/core/PadState.h の handButtons）。
const HAND_BUTTONS = [['trigger', 'トリガー'], ['grab', '握り'], ['a', 'A'], ['b', 'B'], ['x', 'X'], ['y', 'Y'],
                      ['stick', 'スティック押し込み'], ['menu', 'メニュー'], ['bumper', 'バンパー'], ['up', '十字 上'],
                      ['down', '十字 下'], ['left', '十字 左'], ['right', '十字 右']];

// このシーンがパッドを使うか（使わないシーンでは何も送らない）。
function padWanted() {

  const assets = (sceneData.events && sceneData.events.assets) || [];
  return assets.some((a) => (a.nodes || []).some((n) => n.kind === 'onPad'));
}

function bindPads(enabled) {
  const sent = new Map();   // 番号 → { text, at }
  const queue = [];         // まだ送っていない状態（押した順を保つ）
  let sending = false;
  let wanted = false;
  let wantedAt = 0;
  async function pump() {
    if (sending) return;
    sending = true;
    while (queue.length) await send('pad', queue.shift(), false, 500);
    sending = false;
  }
  function push(msg) {
    // 送るのが追い付かないときは、ボタンが同じ状態を新しい値で置き換える（押した・離したは捨てない）。
    const last = queue[queue.length - 1];
    if (last && last.pad === msg.pad && msg.connected && last.connected &&
        last.buttons.join() === msg.buttons.join()) queue.pop();
    queue.push(msg);
    pump();
  }
  const round = (v) => Math.round((Number.isFinite(v) ? v : 0) * 100) / 100;
  function read(gp) {
    const value = (i) => { const b = gp.buttons[i]; return b ? Math.max(b.value || 0, b.pressed ? 1 : 0) : 0; };
    const analog = (i) => { const b = gp.buttons[i]; return b ? round(typeof b.value === 'number' ? b.value : +b.pressed) : 0; };
    // 真ん中の細かい揺れでは送らない（遊びはサーバーがこれより広く切る）。上が + 。
    const stick = (i) => {
      const x = gp.axes[i] || 0, y = gp.axes[i + 1] || 0;
      return Math.hypot(x, y) < 0.1 ? [0, 0] : [round(x), round(-y)];
    };
    const [lx, ly] = stick(0), [rx, ry] = stick(2);
    return { pad: gp.index + 1, connected: true,
             buttons: PAD_BUTTONS.filter((_, i) => value(i) > 0.5),
             lx, ly, rx, ry, lt: analog(6), rt: analog(7) };
  }
  setInterval(() => {
    const now = performance.now();
    if (now - wantedAt > 250) {
      wantedAt = now;
      wanted = !!(sceneData && enabled() && padWanted());
    }
    let pads = [];
    if (wanted && enabled() && !document.hidden && navigator.getGamepads) {
      try { pads = navigator.getGamepads(); } catch (_) { pads = []; }
    }
    const alive = new Set();
    for (const gp of pads) {
      if (!gp || !gp.connected || gp.index > 3) continue;
      alive.add(gp.index + 1);
      const msg = read(gp);
      const text = JSON.stringify(msg);
      const old = sent.get(msg.pad);
      if (old && old.text === text && now - old.at < 300) continue;
      sent.set(msg.pad, { text, at: now });
      push(msg);
    }
    for (const n of sent.keys()) {
      if (alive.has(n)) continue;
      sent.delete(n);
      push({ pad: n, connected: false, buttons: [] });
    }
  }, 16);
}