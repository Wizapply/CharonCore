// アセットパネルのフォルダ（app.js の後に読む）。Unity の Project ウィンドウと同じく、左に
// フォルダの木、右に開いているフォルダの中身。フォルダは assets/ の本物のフォルダで、
// 木はサーバーの GET assets/tree（/scene の assetTreeVersion が変わったときだけ取り直す）。
//
//   🧱 作成          … 組み込み（Box・ライト・地面など）
//   📍 このシーン     … このシーンだけの資産（中身がシーンの XML に入る）
//   📁 assets        … assets/ のフォルダ。中のファイルを種類ごとのタイルで並べる
//
// フォルダの作成・名前の変更・タイル（ファイル / フォルダ）のドラッグでの移動はサーバーが
// 本当のファイルを動かし、全部のシーンの参照を書き換える（edit.asset.mkdir / rename / move）。
// scenes / events / formulas / prefabs / nodebeams / ui / terrains / transmissions はエンジンが
// 名前で引くフォルダ（🗂）: フォルダ自体は動かせないが、中にサブフォルダを作って整理できる
// （エンジンはサブフォルダまで名前で探す）。中のファイルは同じ種類のフォルダの中でだけ動かせ、
// 名前（= 資産の名前）はここでは変えない。formulas/lib（関数ファイル）は固定（🔒）。
//
// 中身のタイルは app.js の renderAssets が種類ごとに組んで渡す（pieces）。ここはどの
// フォルダに何を並べるかと、木・パンくず・ドラッグ・右クリックのフォルダの操作。

let assetTree = { version: -1, entries: [], dirs: new Map(), byPath: new Map(), truncated: false };
let assetTreeLoading = false;
// 開いている場所: ':create' / ':scene' / assets/ 相対のフォルダ（'' = assets/）。
let assetFolder = ':create';
// 木で開いているフォルダ（'' = assets/）。
let assetTreeOpen = new Set(['']);
try {
  const f = localStorage.getItem('assets-folder');
  if (f !== null) assetFolder = f;
  const open = JSON.parse(localStorage.getItem('assets-tree-open') || '[""]');
  if (Array.isArray(open)) assetTreeOpen = new Set(open);
} catch (e) { /* ignore */ }

// 名前で引くフォルダ（サーバーの AssetFolders の kNamedKinds と同じ一覧）。
const ASSET_NAMED = ['scenes', 'events', 'formulas', 'prefabs', 'nodebeams', 'ui', 'terrains',
                     'transmissions'];
// 名前で引くフォルダのうち、資産のタイル（pieces.kinds の「名前 → タイル」）で並べるものと、
// その中で資産として数えるファイルの種類（サーバーの kindOfFile）。
const ASSET_KIND_DIRS = { scenes: 'scene', events: 'event', formulas: 'formula', prefabs: 'prefab',
                          nodebeams: 'nodebeam', ui: 'ui', terrains: 'terrain' };
const ASSET_FILE_ICON = {
  image: '🖼&#xFE0E;', hdr: '🌄', audio: '🔊', font: '🔤', data: '📈', robot: '🤖',
  terrain: '⛰&#xFE0E;', formulalib: '📚', transmission: '⚙&#xFE0E;', scene: '🗂&#xFE0E;',
  event: '⚡&#xFE0E;', formula: '🧮', prefab: '🧩', nodebeam: '🕸', ui: '🖼&#xFE0E;', file: '📄',
};
const ASSET_FILE_LABEL = {
  image: 'image', hdr: 'hdr', audio: 'audio', font: 'font', data: 'data', robot: 'robot',
  formulalib: 'functions', transmission: 'transmission', file: 'file',
};

function assetTopOf(path) { return path.split('/')[0]; }
// 名前で引くフォルダの中なら、そのフォルダの名前（外なら ''）。
function assetNamedKindOf(path) { return path !== '' && ASSET_NAMED.includes(assetTopOf(path)) ? assetTopOf(path) : ''; }
// 動かせない・名前を変えられない物（サーバーが一覧に付ける fixed。assets/ そのものも）。
function assetFixed(path) { const e = assetTree.byPath.get(path); return path === '' || !!(e && e.fixed); }
// 中へ入れられない（フォルダを作れない）フォルダ（サーバーの sealed）。
function assetSealed(path) { const e = assetTree.byPath.get(path); return !!(e && e.sealed); }
// 語幹（拡張子を落としたファイル名）。
function assetStemOf(path) { const n = path.slice(path.lastIndexOf('/') + 1); const i = n.lastIndexOf('.'); return i > 0 ? n.slice(0, i) : n; }
function assetParentOf(path) { const i = path.lastIndexOf('/'); return i < 0 ? '' : path.slice(0, i); }
function assetNameOf(path) { return path.slice(path.lastIndexOf('/') + 1); }
function assetSaveState() {
  try {
    localStorage.setItem('assets-folder', assetFolder);
    localStorage.setItem('assets-tree-open', JSON.stringify(Array.from(assetTreeOpen)));
  } catch (e) { /* ignore */ }
}

// サーバーの木の版が変わったら取り直す（取り直したら一覧を組み直させる）。
function assetTreeRefresh() {
  if (!sceneData || assetTreeLoading) return;
  const v = sceneData.assetTreeVersion;
  if (v === undefined || v === assetTree.version) return;
  assetTreeLoading = true;
  fetch('assets/tree').then((r) => r.ok ? r.json() : null).then((j) => {
    assetTreeLoading = false;
    if (!j) return;
    const dirs = new Map([['', []]]);
    for (const e of j.entries || []) {
      if (e.kind === 'dir' && !dirs.has(e.path)) dirs.set(e.path, []);
    }
    for (const e of j.entries || []) {
      const parent = assetParentOf(e.path);
      if (!dirs.has(parent)) dirs.set(parent, []);
      dirs.get(parent).push(e);
    }
    const byPath = new Map();
    for (const e of j.entries || []) byPath.set(e.path, e);
    assetTree = { version: v, entries: j.entries || [], dirs: dirs, byPath: byPath,
                  truncated: !!j.truncated };
    // 開いていたフォルダが消えた（移した・名前を変えた）なら、残っている親へ。
    if (!assetFolder.startsWith(':')) {
      while (assetFolder !== '' && !dirs.has(assetFolder)) assetFolder = assetParentOf(assetFolder);
    }
    assetListKey = '';  // app.js: 次の renderAssets で組み直す
    renderAssets();
  }).catch(() => { assetTreeLoading = false; });
}

// renderAssets の比較の鍵（フォルダを移る・木が変わったら組み直す）。
function assetFolderKey() {
  assetTreeRefresh();
  return assetFolder + '@' + assetTree.version + '@' + Array.from(assetTreeOpen).join(',');
}

function openAssetFolder(path) {
  assetFolder = path;
  if (!path.startsWith(':')) {
    // 開いたフォルダまでの木を開く。
    let p = path;
    assetTreeOpen.add('');
    while (p !== '') { assetTreeOpen.add(p); p = assetParentOf(p); }
  }
  assetSaveState();
  assetListKey = '';
  renderAssets();
}
function toggleAssetTreeNode(path, ev) {
  if (ev) ev.stopPropagation();
  if (assetTreeOpen.has(path)) assetTreeOpen.delete(path); else assetTreeOpen.add(path);
  assetSaveState();
  assetListKey = '';
  renderAssets();
}

// 左の木（🧱 作成・📍 このシーン・📁 assets の下のフォルダ）。
function assetTreeHtml() {
  const row = (attrs, depth, caret, icon, label, cur, title) =>
    '<div class="atNode' + (cur ? ' cur' : '') + '" style="--depth:' + depth + '" ' + attrs +
    (title ? ' title="' + ndEsc(title) + '"' : '') + '>' +
    '<span class="atCaret">' + caret + '</span><span class="atIcon">' + icon + '</span>' +
    '<span class="atLabel">' + label + '</span></div>';
  let h = row('onclick="openAssetFolder(\':create\')"', 0, '', '🧱', '作成',
              assetFolder === ':create', '組み込み（Box・ライト・地面など）');
  h += row('onclick="openAssetFolder(\':scene\')"', 0, '', '📍', 'このシーン',
           assetFolder === ':scene', 'このシーンだけの資産（中身はシーンの XML に入る）');
  const walk = (path, depth) => {
    const children = (assetTree.dirs.get(path) || []).filter((e) => e.kind === 'dir');
    const open = assetTreeOpen.has(path);
    const caret = children.length
      ? '<span onclick="toggleAssetTreeNode(this.parentNode.parentNode.dataset.folder, event)">' +
        (open ? '▾' : '▸') + '</span>'
      : '';
    const fixed = assetFixed(path), sealed = assetSealed(path);
    const named = path !== '' && !path.includes('/') && ASSET_NAMED.includes(path);
    h += row('data-folder="' + ndEsc(path) + '"' + (sealed ? '' : ' data-dropdir="' + ndEsc(path) + '"') +
             ' onclick="openAssetFolder(this.dataset.folder)"' +
             (!fixed ? ' draggable="true" data-apath="' + ndEsc(path) + '"' : ''),
             depth, caret, path === '' ? '📁' : (sealed ? '🔒' : (named ? '🗂&#xFE0E;' : (open ? '📂' : '📁'))),
             ndEsc(path === '' ? 'assets' : assetNameOf(path)), assetFolder === path,
             'assets/' + path +
             (sealed ? '\n固定のフォルダ（中は整理できません）'
              : named ? '\n名前で引くフォルダ（フォルダ自体は動かせません。中にサブフォルダを作って整理できます）'
              : '\nドラッグで別のフォルダへ移す ／ 右クリック: フォルダの操作'));
    if (open) for (const c of children) walk(c.path, depth + 1);
  };
  walk('', 0);
  if (assetTree.truncated) {
    h += '<div class="atNote">一覧が多すぎるので途中までです</div>';
  }
  return h;
}

// 右の中身。pieces = app.js の renderAssets が組んだタイル。
function assetContentHtml(pieces) {
  const tile = pieces.tile;
  if (assetFolder === ':create') return pieces.create;
  if (assetFolder === ':scene') {
    return pieces.local ||
      '<div class="asEmpty">このシーンだけのアセットはありません（右クリック → 新しいイベントなど）</div>';
  }
  const path = assetFolder;
  // パンくず（assets ▸ models ▸ v6）。
  let crumb = '<div class="asCrumb"><span class="link" onclick="openAssetFolder(\'\')">assets</span>';
  let acc = '';
  for (const seg of path === '' ? [] : path.split('/')) {
    acc = acc ? acc + '/' + seg : seg;
    crumb += ' ▸ <span class="link" data-folder="' + ndEsc(acc) +
             '" onclick="openAssetFolder(this.dataset.folder)">' + ndEsc(seg) + '</span>';
  }
  if (assetSealed(path)) crumb += ' <span class="asLock">🔒 固定のフォルダ</span>';
  else if (assetNamedKindOf(path)) crumb += ' <span class="asLock">🗂 名前で引くフォルダ（中は名前で探します）</span>';
  crumb += '</div>';
  let h = crumb;
  const items = assetTree.dirs.get(path) || [];
  // フォルダのタイル（ダブルクリックで開く・ドロップ先・ドラッグで移す）。
  for (const e of items) {
    if (e.kind !== 'dir') continue;
    const fixed = e.fixed, sealed = e.sealed;
    h += '<div class="asItem folder" data-folder="' + ndEsc(e.path) + '"' +
      (sealed ? '' : ' data-dropdir="' + ndEsc(e.path) + '"') +
      (fixed ? '' : ' draggable="true" data-apath="' + ndEsc(e.path) + '"') +
      ' ondblclick="openAssetFolder(this.dataset.folder)" title="' +
      ndEsc('assets/' + e.path + '\nダブルクリック: 開く' + (fixed ? '' : ' ／ ドラッグ: 別のフォルダへ移す')) +
      '"><span class="ico">' + (sealed ? '🔒' : (fixed ? '🗂&#xFE0E;' : '📁')) + '</span><span class="name">' +
      ndEsc(assetNameOf(e.path)) + '</span><span class="kind">folder</span></div>';
  }
  // ファイルのタイル。名前で引くフォルダ（とそのサブフォルダ）の資産は、その種類のタイル
  // （pieces.kinds の名前 → タイル）にドラッグの印を足して並べる。モデルは置ける、他は情報と
  // ドラッグでの移動・名前の変更。
  const kindTop = assetNamedKindOf(path);
  const assetKind = ASSET_KIND_DIRS[kindTop];
  const kindTiles = assetKind ? pieces.kinds[kindTop] : null;
  const withDrag = (html, p) =>
    html.replace('<div class="asItem', '<div data-apath="' + ndEsc(p) + '" draggable="true" class="asItem');
  for (const e of items) {
    if (e.kind === 'dir') continue;
    if (kindTiles && e.kind === assetKind) {
      const t = kindTiles.get(assetStemOf(e.path));
      if (t) { h += withDrag(t, e.path); continue; }
    }
    if (e.kind === 'model' || e.kind === 'splat') {
      h += pieces.modelTile(e.path);
      continue;
    }
    const name = assetNameOf(e.path);
    const robot = e.kind === 'robot';
    const renamable = !e.fixed && !kindTop;
    h += tile('data-apath="' + ndEsc(e.path) + '" data-afile="1"' + (e.fixed ? '' : ' draggable="true"') +
              (robot ? ' onclick="send(\'edit.import\', { file: this.dataset.apath })"' : ''),
              'assets/' + e.path + (robot ? '\nクリック: 今のシーンに取り込む' : '') +
              (e.fixed ? '' : '\nドラッグ: 別のフォルダへ移す' + (renamable ? ' ／ 右クリック: 名前の変更' : '')),
              ASSET_FILE_ICON[e.kind] || '📄', ndEsc(name), ASSET_FILE_LABEL[e.kind] || e.kind);
  }
  // 名前で引くフォルダの直下: ファイルがまだ無い資産（保存していない新しいテレインなど）も出す。
  if (kindTiles && path === kindTop) {
    const onDisk = new Set();
    for (const e of assetTree.entries) {
      if (e.kind === assetKind && assetTopOf(e.path) === kindTop) onDisk.add(assetStemOf(e.path));
    }
    for (const [name, t] of kindTiles) if (!onDisk.has(name)) h += t;
  }
  if (h === crumb) h += '<div class="asEmpty">空のフォルダです' +
    (assetSealed(path) ? '' : '（タイルをここへドラッグして移せます）') + '</div>';
  return h;
}

// renderAssets が #assetList に入れる HTML（木は #assetTree に直接入れる）。
function assetFolderHtml(pieces) {
  const tree = document.getElementById('assetTree');
  if (tree) tree.innerHTML = assetTreeHtml();
  return assetContentHtml(pieces);
}

// ---- フォルダの操作（サーバーが本当のファイルを動かす）-------------------------------
async function newAssetFolder(parent) {
  const raw = await uiPrompt('新しいフォルダの名前（英数字と _ -）。場所: assets/' + parent, 'new_folder',
                             { title: 'フォルダの作成' });
  if (raw === null) return;
  const name = String(raw).trim();
  if (!name) return;
  await send('edit.asset.mkdir', { parent: parent, name: name });
}
async function renameAssetPath(path) {
  const base = assetNameOf(path);
  const cur = base.includes('.') ? base.replace(/\.[^.]*$/, '') : base;  // ファイルは語幹だけ
  const raw = await uiPrompt('新しい名前（英数字と _ -。ファイルの拡張子はそのまま）。\n' +
                             '使っているシーン・資産の参照は書き換えます。', cur,
                             { title: '名前の変更: assets/' + path });
  if (raw === null) return;
  const name = String(raw).trim();
  if (!name) return;
  await send('edit.asset.rename', { path: path, name: name });
}
function moveAssetPaths(paths, to) {
  const list = paths.filter((p) => p && p !== to && assetParentOf(p) !== to &&
                                   !(to === p || to.startsWith(p + '/')));
  if (!list.length) return;
  send('edit.asset.move', { paths: list, to: to });
}

// ドラッグ（タイル / 木のフォルダ → フォルダのタイル / 木のフォルダ / パンくず）。
(function () {
  const panel = document.getElementById('assets');
  if (!panel) return;
  const TYPE = 'application/x-charon-asset';
  const isAsset = (e) => e.dataTransfer && Array.from(e.dataTransfer.types || []).includes(TYPE);
  panel.addEventListener('dragstart', (e) => {
    const t = e.target.closest ? e.target.closest('[data-apath][draggable="true"]') : null;
    if (!t) return;
    e.dataTransfer.setData(TYPE, t.dataset.apath);
    e.dataTransfer.setData('text/plain', 'assets/' + t.dataset.apath);
    e.dataTransfer.effectAllowed = 'move';
  });
  const target = (e) => e.target.closest ? e.target.closest('[data-dropdir]') : null;
  let over = null;
  const mark = (el) => {
    if (over === el) return;
    if (over) over.classList.remove('dropover');
    over = el;
    if (over) over.classList.add('dropover');
  };
  panel.addEventListener('dragover', (e) => {
    if (!isAsset(e)) return;
    const t = target(e);
    mark(t);
    if (!t) return;
    e.preventDefault();
    e.dataTransfer.dropEffect = 'move';
  });
  panel.addEventListener('dragleave', (e) => {
    if (isAsset(e) && !panel.contains(e.relatedTarget)) mark(null);
  });
  panel.addEventListener('drop', (e) => {
    if (!isAsset(e)) return;
    const t = target(e);
    mark(null);
    if (!t) return;
    e.preventDefault();
    moveAssetPaths([e.dataTransfer.getData(TYPE)], t.dataset.dropdir);
  });
  panel.addEventListener('dragend', () => mark(null));
})();

// 右クリック（フォルダとファイル）。app.js の #assets の右クリックより先に受け、扱った
// ものは止める（モデルのタイルは app.js のメニューに名前の変更を足す = assetFileMenuItems）。
(function () {
  const panel = document.getElementById('assets');
  if (!panel) return;
  panel.addEventListener('contextmenu', (e) => {
    if (!owner || !sceneData || sceneData.mode !== 'editor' || !isEditorCam()) return;
    const folder = e.target.closest ? e.target.closest('[data-folder]') : null;
    if (folder && !folder.classList.contains('link')) {
      const path = folder.dataset.folder;
      const fixed = assetFixed(path), sealed = assetSealed(path);
      e.stopImmediatePropagation();
      showContextMenu(e, [
        { head: '📁 assets/' + path },
        { label: '開く', onClick: () => openAssetFolder(path) },
        { label: '📁 新しいフォルダ（この中に）…', disabled: sealed, onClick: () => newAssetFolder(path) },
        { label: '✏️ 名前を変更…', disabled: fixed,
          hint: fixed ? 'エンジンが決まった場所を読むフォルダ' : '参照も書き換える',
          onClick: () => renameAssetPath(path) },
      ]);
      return;
    }
    const file = e.target.closest ? e.target.closest('[data-afile]') : null;
    if (file) {
      const path = file.dataset.apath;
      const named = !!assetNamedKindOf(path);
      e.stopImmediatePropagation();
      showContextMenu(e, [
        { head: '📄 assets/' + path },
        { label: '✏️ 名前を変更…', disabled: assetFixed(path) || named,
          hint: named ? '名前で引くフォルダの中のファイル（名前 = 資産の名前）' : '参照も書き換える',
          onClick: () => renameAssetPath(path) },
      ]);
      return;
    }
    // 自由なフォルダの何もない所: フォルダを作る（作成・このシーン・固定のフォルダでは
    // app.js の今までのメニュー）。
    const onTile = e.target.closest ? e.target.closest('.asItem') : null;
    if (!onTile && !assetFolder.startsWith(':') && !assetSealed(assetFolder) &&
        e.target.closest && e.target.closest('#assetList')) {
      e.stopImmediatePropagation();
      // 名前で引くフォルダでは、その種類の新しい資産も作れる（置き場は種類のフォルダの直下）。
      const kind = assetNamedKindOf(assetFolder);
      const NEW = {
        events: { label: '✨ 新しいイベント（グローバル）…', onClick: () => newEventAsset(true) },
        formulas: { label: '🧮 新しい計算式…', onClick: newFormulaAsset },
        prefabs: { label: '🧩 新しい（空の）プレハブ…', onClick: newPrefabAsset },
        nodebeams: { label: '🕸 新しい（空の）ノード＆ビーム構造…', onClick: newNodeBeamAsset },
        terrains: { label: '⛰ 新しいテレイン…', onClick: newTerrain },
      };
      showContextMenu(e, [
        { head: '📁 assets/' + assetFolder },
        { label: '📁 新しいフォルダ…', onClick: () => newAssetFolder(assetFolder) },
        NEW[kind] && { sep: true },
        NEW[kind],
      ]);
    }
  }, true);
})();

// モデルのタイル（app.js のメニュー）に足す項目。
function assetFileMenuItems(path) {
  return [
    { sep: true },
    { label: '✏️ 名前を変更…', hint: '参照も書き換える', onClick: () => renameAssetPath(path) },
  ];
}
