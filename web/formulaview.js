// 計算式（🧮）のノードエディタの「ノードの中にノード」。
//
// 数式のテキストで関数（def）を使った計算式は、サーバーが呼び出しを展開した平らな
// グラフを返す（ノードごとの group = 呼び出しの id、groups = 呼び出しの一覧 =
// FormulaGraphDesc::groups）。ここではそれを階層の「見え方」に組み直す:
//   * いま見ている階層（fvLevel。'' = 一番外、あとは呼び出しの id）のノードはそのまま
//   * その階層から呼んだ関数は 1 つの箱（左に引数、右に出力のポート）。ダブルクリックで中へ
//   * 箱の中では、左端に引数のピン（▶）、右端に出力のピン（◀）。外の値はピンから入る
//   * 入力・定数・time / dt のノードは式全体で共有なので、中の階層では写しとして出す
//   * テキストに見出し（# ---- 見出し）が 2 つ以上あれば、一番外は見出しごとに 1 つの箱に
//     まとめる（fvGraph が見出しを「呼び出し」と同じ形の仮の箱にする）
// ノードと箱には、変数の名前（label）とコメント（note = 計算式の notes の番号）を出す。
// 位置はこのファイルが階層ごとに並べ直す（サーバーの FormulaText.cpp の layout と同じ
// 考え方の簡易版）。テキストが正の計算式なので、ドラッグした位置はこのページだけが
// 覚え（サーバーへは送らない）、ノードの中身を直すと app.js の fEditAllowed が確かめる
// （直すとテキストと関数は捨てられて平らなノードになる）。
//
// app.js からの入口: fvActive / fvRenderNodes / fvDrawWires / fvMoved / fvItemFromNum。
// 読む順は app.js の後（app.js のトップレベルの関数・定数を使う）。

let fvLevelOf = {};    // 計算式の名前 → いま見ている階層（呼び出しの id、'' = 一番外）
let fvPosOf = {};      // 計算式の名前 → 階層 → 項目のキー → {x, y}（ドラッグした位置）
let fvView = null;     // いま描いている見え方 {items, wires, byNum, level}
let fvViewKey = '';

// 関数の呼び出しを持つ計算式（テキストから起こしたもの）なら階層で見せる。
function fvActive() {
  if (typeof ndKind === 'undefined' || ndKind !== 'formula') return false;
  const f = fvGraph();
  return !!(f && f.groups && f.groups.length);
}

// 見出しを箱にしたグラフ（見出しが 2 つ未満なら元のまま）。元のノード・線・番号はそのままで、
// 一番外のノードの group と呼び出しの parent を、見出しの仮の箱（id "s:0" …）に付け替える。
// 箱の引数 = 見出しの外で作って中で使う値、出力 = 中で作って外で使う値（名前は変数の名前）。
let fvGraphOf = null, fvGraphSrc = null;
function fvGraph() {
  const f = currentFormula();
  if (f === fvGraphSrc) return fvGraphOf;
  fvGraphSrc = f;
  fvGraphOf = f ? fvSectioned(f) : f;
  return fvGraphOf;
}
function fvSectioned(f) {
  const shared = (n) => !n.group && FV_SHARED.has(n.type);
  const first = {};   // 見出し → 最初の行
  const see = (title, line) => {
    const t = title || '';
    if (!(t in first) || line < first[t]) first[t] = line || 0;
  };
  for (const n of f.nodes || []) if (!n.group && !shared(n)) see(n.section, n.line);
  for (const g of f.groups || []) if (!g.parent) see(g.section, g.line);
  const titles = Object.keys(first).sort((a, b) => first[a] - first[b]);
  if (titles.length < 2) return f;
  const sid = {};
  titles.forEach((t, i) => { sid[t] = 's:' + i; });
  const nodes = (f.nodes || []).map((n) => (n.group || shared(n)) ? n
    : Object.assign({}, n, { group: sid[n.section || ''] }));
  const groups = (f.groups || []).map((g) => g.parent ? g
    : Object.assign({}, g, { parent: sid[g.section || ''], top: true }));
  const gById = {}, nById = {};
  for (const g of groups) gById[g.id] = g;
  for (const n of nodes) nById[n.id] = n;
  const secOf = (id) => {
    let c = (nById[id] || {}).group || '';
    let guard = 0;
    while (c && !c.startsWith('s:') && guard++ < 256) c = (gById[c] || {}).parent || '';
    return c;
  };
  // 値の名前: 変数の名前か、関数の出力を受けた変数の名前。
  const outName = {};
  for (const g of groups) {
    const got = (g.label || '').split(', ');
    (g.outputNodes || []).forEach((id, j) => {
      if (id < 0 || !g.top) return;
      const v = got.length > j && got[j] && got[j] !== '_' ? got[j] : g.outputs[j];
      if (!outName[id]) outName[id] = v === '_ret' ? g.func : v;
    });
  }
  const nameOf = (id) => outName[id] || (nById[id] || {}).label || '値 #' + id;
  const sec = titles.map((t, i) => ({
    id: 's:' + i, func: t || 'はじめ', parent: '', line: first[t], isSection: true,
    params: [], outputs: [], paramNodes: [], outputNodes: [], signals: [],
  }));
  const byId = {};
  for (const s of sec) byId[s.id] = s;
  for (const w of f.wires || []) {
    const a = secOf(w.from), b = secOf(w.to);
    if (!a || !b || a === b) continue;
    if (!byId[b].paramNodes.includes(w.from)) {
      byId[b].paramNodes.push(w.from);
      byId[b].params.push(nameOf(w.from));
    }
    if (!byId[a].outputNodes.includes(w.from)) {
      byId[a].outputNodes.push(w.from);
      byId[a].outputs.push(nameOf(w.from));
    }
  }
  for (const n of nodes) if (n.type === 'out' && byId[n.group]) byId[n.group].signals.push(n.name);
  return Object.assign({}, f, { nodes: nodes, groups: sec.concat(groups), sectioned: true });
}

// コメント（ノードと呼び出しは計算式の notes の番号で持つ）。
function fNoteText(i) {
  const f = currentFormula();
  return i === undefined || i === null || !f ? '' : ((f.notes || [])[i] || '');
}

function fvLevel() {
  const f = fvGraph();
  if (!f) return '';
  const lv = fvLevelOf[f.name] || '';
  // 式を直して呼び出しが消えた・番号が変わったら一番外へ戻る。
  if (lv && !(f.groups || []).some((g) => g.id === lv)) {
    delete fvLevelOf[f.name];
    return '';
  }
  return lv;
}
function fvGo(level) {
  const f = currentFormula();
  if (!f) return;
  fvLevelOf[f.name] = level || '';
  ndGraphKey = '';
  fvViewKey = '';
  renderFormulaEditor(true);
  ndPanTo(0, 0);   // 階層の左上から見せる（倍率はそのまま）
}

const FV_SHARED = new Set(['in', 'const', 'time', 'dt']);

// 見え方を組む。items: {key, num, type: node|shared|box|pin|pout, ...}、
// wires: {from, fromPort, to, port}（キーで）。
function fvBuild(g, level) {
  const groups = {};
  for (const gr of g.groups || []) groups[gr.id] = gr;
  const nodes = {};
  for (const n of g.nodes || []) nodes[n.id] = n;
  const lg = level ? groups[level] : null;
  const items = [];
  const byKey = {};
  let nextNeg = -1;
  const add = (it) => { byKey[it.key] = it; items.push(it); return it; };

  // その階層での代表: 自分の階層のノード / その階層から呼んだ箱 / 見えない（null）。
  const repOf = (id) => {
    const n = nodes[id];
    if (!n) return null;
    const gid = n.group || '';
    if (gid === level) return { key: 'n' + id };
    let c = gid;
    let guard = 0;
    while (c && groups[c] && (groups[c].parent || '') !== level && guard++ < 256) {
      c = groups[c].parent || '';
    }
    if (c && groups[c] && (groups[c].parent || '') === level) return { key: 'g' + c, group: c };
    return null;
  };

  for (const n of g.nodes || []) {
    if ((n.group || '') === level) add({ key: 'n' + n.id, num: n.id, type: 'node', n: n });
  }
  for (const gr of g.groups || []) {
    if ((gr.parent || '') === level) {
      const count = (g.nodes || []).filter((n) => {
        let c = n.group || '';
        while (c) { if (c === gr.id) return true; c = (groups[c] && groups[c].parent) || ''; }
        return false;
      }).length;
      add({ key: 'g' + gr.id, num: nextNeg--, type: 'box', group: gr, count: count });
    }
  }
  if (lg) {
    (lg.params || []).forEach((p, i) => {
      const src = nodes[(lg.paramNodes || [])[i]];
      add({ key: 'p' + i, num: nextNeg--, type: 'pin', name: p, src: src });
    });
    (lg.outputs || []).forEach((o, j) => {
      add({ key: 'o' + j, num: nextNeg--, type: 'pout', name: o });
    });
  }

  const wires = [];
  const seen = new Set();
  const push = (from, fromPort, to, port) => {
    if (!from || !to || from === to) return;
    const k = from + ':' + fromPort + '>' + to + ':' + port;
    if (seen.has(k)) return;
    seen.add(k);
    wires.push({ from: from, fromPort: fromPort, to: to, port: port });
  };
  // 線の出どころ（ノード A の値）をこの階層のキーとポートに。
  const source = (a, fromPort) => {
    const r = repOf(a);
    if (r) {
      if (r.group) {
        const j = (groups[r.group].outputNodes || []).indexOf(a);
        return j >= 0 ? { key: r.key, port: j } : null;  // 箱の中だけで使う値
      }
      return { key: r.key, port: fromPort };
    }
    if (lg) {
      const i = (lg.paramNodes || []).indexOf(a);
      if (i >= 0) return { key: 'p' + i, port: 0 };
    }
    const n = nodes[a];
    if (n && !n.group && FV_SHARED.has(n.type)) {  // 共有の入力・定数の写し
      const key = 's' + a;
      if (!byKey[key]) add({ key: key, num: a, type: 'shared', n: n });
      return { key: key, port: 0 };
    }
    return null;
  };
  for (const w of g.wires || []) {
    const rb = repOf(w.to);
    if (rb && rb.group) {
      // 箱の中のノードへ入る線: 引数として渡した値だけを箱のポートへ引く。
      const i = (groups[rb.group].paramNodes || []).indexOf(w.from);
      const rs = repOf(w.from);
      if (i < 0 || (rs && rs.key === rb.key)) continue;
      const s = source(w.from, w.fromPort || 0);
      if (s) push(s.key, s.port, rb.key, i);
      continue;
    }
    if (rb) {
      const s = source(w.from, w.fromPort || 0);
      if (s) push(s.key, s.port, rb.key, w.port || 0);
      continue;
    }
    // 階層の外へ出る値: 出力のピンへ。
    if (lg) {
      const j = (lg.outputNodes || []).indexOf(w.from);
      if (j >= 0) {
        const s = source(w.from, w.fromPort || 0);
        if (s) push(s.key, s.port, 'o' + j, 0);
      }
    }
  }
  if (lg) {  // 呼び手が使っていない出力も、どこから出るかは見せる
    (lg.outputNodes || []).forEach((a, j) => {
      const s = a >= 0 ? source(a, 0) : null;
      if (s) push(s.key, s.port, 'o' + j, 0);
    });
  }
  if (g.sectioned && !level) {  // 箱の中だけで使う入力・定数は、一番外には出さない
    const wired = new Set();
    for (const w of wires) { wired.add(w.from); wired.add(w.to); }
    for (let i = items.length - 1; i >= 0; --i) {
      if (items[i].type === 'node' && FV_SHARED.has(items[i].n.type) && !wired.has(items[i].key)) {
        delete byKey[items[i].key];
        items.splice(i, 1);
      }
    }
  }
  const byNum = {};
  for (const it of items) byNum[it.num] = it;
  return { items: items, wires: wires, byKey: byKey, byNum: byNum, level: level };
}

// 項目の入出力のポート名。
function fvPorts(it) {
  if (it.type === 'box') return { ins: it.group.params || [], outs: it.group.outputs || [] };
  if (it.type === 'pin') return { ins: [], outs: [it.name] };
  if (it.type === 'pout') return { ins: [it.name], outs: [] };
  const def = FNODE_DEF[it.n.type];
  return def ? { ins: def.ins, outs: def.outs } : { ins: [], outs: [] };
}
// 項目の下に出す 1 行: ノード = コメント、関数の箱 = 受け取る変数とコメント（無ければ関数の
// 説明）、見出しの箱 = 書いている信号。
function fvNoteOf(it) {
  if (it.type === 'node' || it.type === 'shared') return fNoteText(it.n.note);
  if (it.type !== 'box') return '';
  const g = it.group;
  if (g.isSection) return g.signals.length ? '書く: ' + g.signals.join(' ') : '';
  const own = [g.label ? '→ ' + g.label : '', fNoteText(g.note)].filter((x) => x).join('  ');
  return own || fNoteText(g.doc);
}
function fvHeight(it) {
  const p = fvPorts(it);
  const rows = Math.max(1, p.ins.length, p.outs.length);
  let extra = 0;
  if (it.type === 'box' || it.type === 'pin') extra = 22;
  else if (it.type === 'node' || it.type === 'shared') {
    const def = FNODE_DEF[it.n.type];
    if (def && def.param) extra = 42;
  }
  if (fvNoteOf(it)) extra += 20;
  return 34 + 18 * rows + 8 + extra;
}

// 並べる（列 = 依存の深さ、入力・定数・引数のピンは使う先の左、出力は右端、列の中は
// つながる相手の高さの平均で並べて重ならないように積む）。
function fvLayout(view) {
  const items = view.items;
  const idx = {};
  items.forEach((it, i) => { idx[it.key] = i; });
  const N = items.length;
  const preds = items.map(() => []), succs = items.map(() => []);
  for (const w of view.wires) {
    const a = idx[w.from], b = idx[w.to];
    if (a === undefined || b === undefined || a === b) continue;
    const tb = items[b];
    if ((tb.type === 'node') && ['delay', 'integrate', 'tf', 'dtf', 'ss'].includes(tb.n.type)) continue;
    preds[b].push(a);
    succs[a].push(b);
  }
  const depth = new Array(N).fill(-1);
  const onStack = new Array(N).fill(false);
  const depthOf = (i) => {
    if (depth[i] >= 0) return depth[i];
    if (onStack[i]) return 0;  // 箱をまたぐ輪（中に積分がある）: そこで切る
    onStack[i] = true;
    let d = 0;
    for (const p of preds[i]) d = Math.max(d, depthOf(p) + 1);
    onStack[i] = false;
    depth[i] = d;
    return d;
  };
  for (let i = 0; i < N; ++i) depthOf(i);
  const isSink = (it) => it.type === 'pout' || (it.type === 'node' && it.n.type === 'out');
  for (let i = 0; i < N; ++i) {
    if (preds[i].length || !succs[i].length || isSink(items[i])) continue;
    let m = 1 << 30;
    for (const s of succs[i]) m = Math.min(m, depth[s]);
    depth[i] = Math.max(0, m - 1);
  }
  let maxD = 0;
  for (let i = 0; i < N; ++i) if (!isSink(items[i])) maxD = Math.max(maxD, depth[i]);
  for (let i = 0; i < N; ++i) if (isSink(items[i])) depth[i] = maxD + 1;
  const cols = [];
  for (let c = 0; c <= maxD + 1; ++c) cols.push([]);
  for (let i = 0; i < N; ++i) cols[depth[i]].push(i);

  const GAP = 16, TOP = 40;
  const y = new Array(N).fill(0);
  const placed = new Array(N).fill(false);
  const placeColumn = (col, want) => {
    col.sort((a, b) => want[a] - want[b]);
    let cursor = TOP;
    for (const i of col) {
      y[i] = Math.max(cursor, want[i]);
      cursor = y[i] + fvHeight(items[i]) + GAP;
      placed[i] = true;
    }
  };
  const mean = (list, fallback) => {
    let s = 0, n = 0;
    for (const j of list) if (placed[j]) { s += y[j]; ++n; }
    return n ? s / n : fallback;
  };
  const want = new Array(N).fill(0);
  for (const col of cols) {
    let order = TOP;
    for (const i of col) { want[i] = mean(preds[i], order); order += fvHeight(items[i]) + GAP; }
    placeColumn(col, want);
  }
  for (let c = cols.length - 1; c >= 0; --c) {
    for (const i of cols[c]) want[i] = preds[i].length ? y[i] : mean(succs[i], y[i]);
    placeColumn(cols[c], want);
  }
  for (let c = 0; c < cols.length; ++c) {
    for (const i of cols[c]) { items[i].x = 40 + 230 * c; items[i].y = Math.round(y[i]); }
  }
}

function fvCurrentView() {
  const g = fvGraph();
  const level = fvLevel();
  const key = g.name + '@' + level + '@' + JSON.stringify(g.nodes) + JSON.stringify(g.wires) +
              JSON.stringify(g.groups);
  if (key !== fvViewKey || !fvView) {
    fvView = fvBuild(g, level);
    fvLayout(fvView);
    fvViewKey = key;
  }
  const moved = ((fvPosOf[g.name] || {})[level]) || {};
  for (const it of fvView.items) {
    const m = moved[it.key];
    it.vx = m ? m.x : it.x;
    it.vy = m ? m.y : it.y;
  }
  return fvView;
}

function fvMoved(num, x, y) {
  const g = currentFormula();
  if (!g || !fvView) return;
  const it = fvView.byNum[num];
  if (!it) return;
  const level = fvView.level;
  fvPosOf[g.name] = fvPosOf[g.name] || {};
  fvPosOf[g.name][level] = fvPosOf[g.name][level] || {};
  fvPosOf[g.name][level][it.key] = { x: x, y: y };
}
function fvItemFromNum(num) { return fvView ? fvView.byNum[num] || null : null; }

// 値の札に出すノード id（ノードはそのもの、箱は出力、引数のピン / 出力のピンはその値を出す
// ノード。app.js の fUpdateValues が使う）。
function fvValueIds(num) {
  const it = fvItemFromNum(num);
  if (!it) return [num];
  if (it.type === 'node' || it.type === 'shared') return [it.n.id];
  if (it.type === 'box') return (it.group.outputNodes || []).filter((x) => x >= 0);
  const f = fvGraph();
  const lg = f && fvView && fvView.level ? (f.groups || []).find((g) => g.id === fvView.level) : null;
  if (!lg) return [];
  const i = +String(it.key).slice(1);
  const ids = it.type === 'pin' ? lg.paramNodes : lg.outputNodes;
  const id = ids ? ids[i] : -1;
  return id !== undefined && id >= 0 ? [id] : [];
}

function fvSrcLabel(n) {
  if (!n) return '（呼び手の値）';
  if (n.type === 'const') return '= ' + ((n.params || [])[0] ?? 0);
  if (n.type === 'in') return '← ' + (n.name || '?');
  if (n.type === 'time' || n.type === 'dt') return '← ' + n.type;
  return '（呼び手の値）';
}

function fvItemHtml(it) {
  const pos = 'left:' + it.vx + 'px;top:' + it.vy + 'px';
  if (it.type === 'node' || it.type === 'shared') {
    const def = FNODE_DEF[it.n.type];
    if (!def) return '';
    let h = fNodeHtml(Object.assign({}, it.n, { x: it.vx, y: it.vy }), def);
    if (it.type === 'shared') h = h.replace('class="ndNode fml', 'class="ndNode fml fvShared');
    return h;
  }
  const p = fvPorts(it);
  const rows = Math.max(1, p.ins.length, p.outs.length);
  let h;
  if (it.type === 'box') {
    const gr = it.group;
    const kind = gr.isSection ? '見出し' : gr.library ? '標準ライブラリの関数'
      : gr.module ? '関数ファイル ' + gr.module + '（use）の関数' : '数式の def';
    const doc = fNoteText(gr.doc);
    h = '<div class="ndNode fml fvBox' +
        (gr.isSection ? ' sec' : gr.library ? ' lib' : gr.module ? ' mod' : '') +
        '" data-id="' + it.num + '" data-fvgroup="' + ndEsc(gr.id) + '" style="' + pos + '">' +
        '<div class="ndTitleRow" data-drag="' + it.num + '" title="ダブルクリックで中を開く（' +
        ndEsc(kind) + '、' + gr.line + (gr.isSection ? ' 行目から）' : ' 行目から呼んだもの）') +
        (doc ? '&#10;' + ndEsc(doc) : '') + '">' +
        '<span class="ndName">' + (gr.isSection ? '▦ ' : 'ƒ ') + ndEsc(gr.func) + '</span>' +
        '<span class="fvLine">' + (gr.library ? '📚' : gr.module ? '📦' : 'L' + gr.line) +
        '</span></div>';
  } else {
    const isPin = it.type === 'pin';
    h = '<div class="ndNode fml io fvPin' + (isPin ? '' : ' out') + '" data-id="' + it.num +
        '" style="' + pos + '"><div class="ndTitleRow" data-drag="' + it.num + '" title="' +
        (isPin ? '関数の引数（外から入る値）' : '関数の出力（外へ出る値）') + '">' +
        '<span class="ndName">' + (isPin ? '▶ 引数 ' : '◀ 出力 ') + ndEsc(it.name) +
        '</span></div>';
  }
  h += '<div class="ndPorts">';
  for (let i = 0; i < rows; ++i) {
    h += '<div class="ndPortRow"><span class="pl">' + ndEsc(p.ins[i] || '') +
         '</span><span class="pr">' + ndEsc(p.outs[i] || '') + '</span></div>';
  }
  h += '</div>';
  if (it.type === 'box') {
    h += '<div class="ndBody fvOpen" data-fvopen="' + ndEsc(it.group.id) + '">▸ 開く（' +
         it.count + ' ノード）</div>';
  } else if (it.type === 'pin') {
    h += '<div class="ndBody fvSrc">' + ndEsc(fvSrcLabel(it.src)) + '</div>';
  }
  const note = fvNoteOf(it);
  if (note) h += '<div class="fNote" title="' + ndEsc(note) + '">' + ndEsc(note) + '</div>';
  p.ins.forEach((_, i) => {
    h += '<span class="ndPort fin" style="top:' + (FPORT_Y0 + i * FPORT_DY - 6) + 'px"></span>';
  });
  p.outs.forEach((_, i) => {
    h += '<span class="ndPort fout" style="top:' + (FPORT_Y0 + i * FPORT_DY - 6) + 'px"></span>';
  });
  return h + '</div>';
}

// 見出しの下のパンくず（全体 › 呼び出し › …）。
function fvRenderCrumbs() {
  const el = document.getElementById('fvCrumbs');
  if (!el) return;
  if (!fvActive()) { el.hidden = true; el.innerHTML = ''; return; }
  const g = fvGraph();
  const groups = {};
  for (const gr of g.groups || []) groups[gr.id] = gr;
  const chain = [];
  let c = fvLevel();
  while (c && groups[c]) { chain.unshift(groups[c]); c = groups[c].parent || ''; }
  let h = '<span class="fvCrumb" onclick="fvGo(\'\')">🧮 ' + ndEsc(g.name) + '</span>';
  for (const gr of chain) {
    h += ' › <span class="fvCrumb" onclick="fvGo(\'' + ndEsc(gr.id) + '\')">' + (gr.isSection ? '▦ ' : 'ƒ ') + ndEsc(gr.func) +
         '<small>（' + (gr.library ? '標準ライブラリ' : gr.module ? '📦 ' + ndEsc(gr.module)
                       : gr.line + ' 行目') + '）</small></span>';
  }
  const tops = (g.groups || []).filter((x) => !x.parent).length;
  h += '<span class="fvHint">' + (chain.length
    ? '左の ▶ が入る値、右の ◀ が出る値。外へは ' + ndEsc(chain[chain.length - 1].func) + ' の箱として見える'
    : g.sectioned ? '見出し ' + tops + ' 個を箱にまとめています（▦ = # ---- 見出し）。箱をダブルクリックで中へ'
    : '関数の呼び出し ' + tops + ' 個を箱にまとめています。箱をダブルクリックで中へ') + '</span>';
  el.innerHTML = h;
  el.hidden = false;
}

// app.js の renderFormulaEditor から: ノードの HTML を描く。
function fvRenderNodes() {
  const v = fvCurrentView();
  let h = '';
  for (const it of v.items) h += fvItemHtml(it);
  document.getElementById('ndNodes').innerHTML = h ||
    '<div class="ndEmpty">この階層にはノードがありません。</div>';
  ndFitCanvas(v.items.map((it) => ({ x: it.vx, y: it.vy })));
  fvRenderCrumbs();
  fvDrawWires();
}

// app.js の fDrawWires から（posOverride = ドラッグ中の DOM の位置、num → {x, y}）。
function fvDrawWires(posOverride) {
  const v = fvView || fvCurrentView();
  const pt = (key, out, port) => {
    const it = v.byKey[key];
    if (!it) return null;
    const p = posOverride && posOverride[it.num];
    const x = p ? p.x : it.vx, y = p ? p.y : it.vy;
    return { x: x + (out ? NODE_W : 0), y: y + FPORT_Y0 + port * FPORT_DY };
  };
  let h = '';
  for (const w of v.wires) {
    const p1 = pt(w.from, true, w.fromPort), p2 = pt(w.to, false, w.port);
    if (!p1 || !p2) continue;
    h += '<path class="wire" d="' + ndWirePath(p1, p2) + '"/>';
  }
  document.getElementById('ndWires').innerHTML = h;
}

// 箱の、この計算式のテキストの中の行（ライブラリ・関数ファイルの中の呼び出しは、その外側で
// この式から呼んだ行）。
function fvTextLine(gr) {
  const byId = {};
  for (const g of (fvGraph() || {}).groups || []) byId[g.id] = g;
  let line = gr.line;
  for (let c = gr, guard = 0; c && guard < 256; ++guard) {
    const p = byId[c.parent];
    if (!p || p.isSection) return c.line;
    if (p.library || p.module) line = p.line;
    c = p;
  }
  return line;
}

// 箱のダブルクリック / 「▸ 開く」で中へ。
document.getElementById('ndNodes').addEventListener('dblclick', (e) => {
  if (!fvActive()) return;
  const box = e.target.closest ? e.target.closest('[data-fvgroup]') : null;
  if (box) { e.preventDefault(); fvGo(box.dataset.fvgroup); }
});
document.getElementById('ndNodes').addEventListener('click', (e) => {
  if (!fvActive()) return;
  const open = e.target.closest ? e.target.closest('[data-fvopen]') : null;
  if (open) fvGo(open.dataset.fvopen);
});
