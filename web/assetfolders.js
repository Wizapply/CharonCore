// アセットパネルのフォルダ（app.js の後に読む）。Unity の Project ウィンドウと同じく、左に
// フォルダの木、右に開いているフォルダの中身。フォルダは assets/ の本物のフォルダで、
// 木はサーバーの GET assets/tree（/scene の assetTreeVersion が変わったときだけ取り直す）。
//
//   🧱 作成          … 組み込み（Box・ライト・地面など）
//   📍 このシーン     … このシーンだけの資産（中身がシーンの XML に入る）
//   🗂 種類別のカテゴリ … 名前で引くフォルダを assets と同じ階層に表示
//   📁 assets        … その他のフォルダとファイル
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

// 名前で引くフォルダ（サーバーの kNamedKinds）とタイルの種類（kindOfFile）。
const ASSET_CATEGORIES = new Map([
  ['scenes',        { label: 'シーン',             kind: 'scene' }],
  ['events',        { label: 'イベント',           kind: 'event' }],
  ['formulas',      { label: '計算式',             kind: 'formula' }],
  ['prefabs',       { label: 'プレハブ',           kind: 'prefab' }],
  ['ui',            { label: 'UI',                 kind: 'ui' }],
  ['terrains',      { label: 'テレイン',           kind: 'terrain' }],
]);
const ASSET_NAMED = new Map([...ASSET_CATEGORIES, ['nodebeams', {kind: 'nodebeam'}],
                             ['transmissions', {kind: 'transmission'}]]);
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
function assetNamedKindOf(path) {
  const top = assetTopOf(path);
  // この2種類は名前で参照するが、表示上は assets 内のフォルダ。
  return ASSET_NAMED.has(top) ? top : '';
}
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
      // カテゴリの直下は独立した一覧にする。実パスはサーバーとのやり取りにそのまま使う。
      if (e.kind === 'dir' && ASSET_CATEGORIES.has(e.path)) continue;
      const parent = assetParentOf(e.path);
      if (!dirs.has(parent)) dirs.set(parent, []);
      dirs.get(parent).push(e);
    }
    const byPath = new Map(), onDisk = new Map();
    for (const e of j.entries || []) {
      byPath.set(e.path, e);
      if (e.kind === 'dir') continue;
      e.searchKey = hierarchyKey(e.path);
      const top = assetTopOf(e.path);
      if (ASSET_NAMED.get(top)?.kind !== e.kind) continue;
      if (!onDisk.has(top)) onDisk.set(top, new Set());
      onDisk.get(top).add(assetStemOf(e.path));
    }
    assetTree = { version: v, entries: j.entries || [], dirs: dirs, byPath: byPath,
                  onDisk, truncated: !!j.truncated };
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
  pendingAsset = null;  // 応答待ちに別の場所へ移った場合は、手動の選択を優先する。
  selectAssetFolder(path);
  renderAssets();
}
function selectAssetFolder(path) {
  assetTools.clearSearch();
  assetFolder = path;
  if (!path.startsWith(':')) {
    // 開いたフォルダまでの木を開く。
    let p = path;
    if (!ASSET_CATEGORIES.has(assetTopOf(path))) assetTreeOpen.add('');
    while (p !== '') { assetTreeOpen.add(p); p = assetParentOf(p); }
  }
  assetSaveState();
  assetListKey = '';
}
function toggleAssetTreeNode(path, ev) {
  if (ev) ev.stopPropagation();
  if (assetTreeOpen.has(path)) assetTreeOpen.delete(path); else assetTreeOpen.add(path);
  assetSaveState();
  assetListKey = '';
  renderAssets();
}

// 左の木（作成・このシーン・種類別のカテゴリ・assets）。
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
  h += row('onclick="openAssetFolder(\':favorites\')"', 0, '', '⭐', 'お気に入り',
           assetFolder === ':favorites', 'このブラウザで登録したアセット');
  h += row('onclick="openAssetFolder(\':recent\')"', 0, '', '🕒', '最近使用',
           assetFolder === ':recent', '最近ダブルクリックしたアセット');
  const walk = (path, depth) => {
    const children = (assetTree.dirs.get(path) || []).filter((e) => e.kind === 'dir');
    const open = assetTreeOpen.has(path);
    const caret = children.length
      ? '<span onclick="toggleAssetTreeNode(this.parentNode.parentNode.dataset.folder, event)">' +
        (open ? '▾' : '▸') + '</span>'
      : '';
    const fixed = assetFixed(path), sealed = assetSealed(path);
    const named = ASSET_CATEGORIES.get(path);
    const icon = named ? ASSET_FILE_ICON[named.kind]
                       : sealed ? '🔒' : open && path ? '📂' : '📁';
    h += row('data-folder="' + ndEsc(path) + '"' + (sealed ? '' : ' data-dropdir="' + ndEsc(path) + '"') +
             ' onclick="openAssetFolder(this.dataset.folder)"' +
             (!fixed ? ' draggable="true" data-apath="' + ndEsc(path) + '"' : ''),
             depth, caret, icon,
             ndEsc(named ? named.label : assetNameOf(path) || 'assets'), assetFolder === path,
             'assets/' + path +
             (sealed ? '\n固定のフォルダ（中は整理できません）'
              : named ? '\n名前で引くフォルダ（フォルダ自体は動かせません。中にサブフォルダを作って整理できます）'
              : '\nドラッグで別のフォルダへ移す ／ 右クリック: フォルダの操作'));
    if (open) for (const c of children) walk(c.path, depth + 1);
  };
  for (const path of ASSET_CATEGORIES.keys()) {
    if (assetTree.dirs.has(path)) walk(path, 0);
  }
  walk('', 0);
  if (assetTree.truncated) {
    h += '<div class="atNote">一覧が多すぎるので途中までです</div>';
  }
  return h;
}

// 右の中身。pieces = app.js の renderAssets が組んだタイル。
function assetContentHtml(pieces) {
  if (assetFolder === ':create') return pieces.create;
  if (assetFolder === ':scene') {
    return pieces.local ||
      '<div class="asEmpty">このシーンだけのアセットはありません（右クリック → 新しいイベントなど）</div>';
  }
  const path = assetFolder;
  // パンくずも左の木と同じ起点にする（イベント ▸ 車両、assets ▸ models ▸ v6）。
  const kindTop = assetNamedKindOf(path);
  const category = ASSET_CATEGORIES.get(kindTop);
  const link = (dir, label) => '<span class="link" data-folder="' + ndEsc(dir) +
    '" onclick="openAssetFolder(this.dataset.folder)">' + ndEsc(label) + '</span>';
  let acc = category ? kindTop : '';
  let crumb = '<div class="asCrumb">' + link(acc, category ? category.label : 'assets');
  for (const seg of path.split('/').slice(category ? 1 : 0)) {
    if (!seg) continue;
    acc = acc ? acc + '/' + seg : seg;
    crumb += ' ▸ ' + link(acc, seg);
  }
  if (assetSealed(path)) crumb += ' <span class="asLock">🔒 固定のフォルダ</span>';
  else if (kindTop) crumb += ' <span class="asLock">名前で参照</span>';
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
  // ローカルはカテゴリ直下にだけ並べる。ファイル移動用のパスは付けない。
  if (kindTop && path === kindTop) h += pieces.localByKind[kindTop] || '';
  for (const e of items) {
    if (e.kind !== 'dir') h += assetFileTile(pieces, e);
  }
  if (path === kindTop && pieces.kinds[kindTop]) {
    h += assetUnsavedTiles(pieces, kindTop);
  }
  if (h === crumb) h += '<div class="asEmpty">空のフォルダです' +
    (assetSealed(path) ? '' : '（タイルをここへドラッグして移せます）') + '</div>';
  return h;
}

function assetFileTile(pieces, e) {
  // ファイルのタイル。名前で引くフォルダ（とそのサブフォルダ）の資産は、その種類のタイル
  // （pieces.kinds の名前 → タイル）にドラッグの印を足して並べる。モデルは置ける、他は情報と
  // ドラッグでの移動・名前の変更。
    const kindTop = assetNamedKindOf(e.path);
    const assetKind = ASSET_NAMED.get(kindTop)?.kind;
    if (e.kind === assetKind) {
      const t = pieces.kinds[kindTop]?.get(assetStemOf(e.path));
      if (t) return t.replace('<div class="asItem', () =>
        '<div data-apath="' + ndEsc(e.path) + '" draggable="true" class="asItem');
    }
    if (e.kind === 'model' || e.kind === 'splat') return pieces.modelTile(e.path);
    const name = assetNameOf(e.path);
    const robot = e.kind === 'robot';
    const preview = ['formulalib', 'formula', 'event', 'nodebeam'].includes(e.kind);
    const renamable = !e.fixed && !kindTop;
    return pieces.tile('data-apath="' + ndEsc(e.path) + '" data-afile="1"' + (e.fixed ? '' : ' draggable="true"') +
              (preview ? ' onclick="previewAsset(this)"' :
               robot ? ' onclick="send(\'edit.import\', { file: this.dataset.apath })"' : ''),
              'assets/' + e.path + (preview ? '\nクリック: 中身を見る' : robot ? '\nクリック: 今のシーンに取り込む' : '') +
              (e.fixed ? '' : '\nドラッグ: 別のフォルダへ移す' + (renamable ? ' ／ 右クリック: 名前の変更' : '')),
              ASSET_FILE_ICON[e.kind] || '📄', ndEsc(name), ASSET_FILE_LABEL[e.kind] || e.kind, '',
              (e.kind === 'formulalib' || (kindTop in pieces.localByKind && e.kind === assetKind)) ? 'global' : '');
}

function assetUnsavedTiles(pieces, kindTop) {
  // 名前で引くフォルダの直下: ファイルがまだ無い資産（保存していない新しいテレインなど）も出す。
  let h = '';
  const onDisk = assetTree.onDisk?.get(kindTop);
  for (const [name, t] of pieces.kinds[kindTop]) if (!onDisk?.has(name)) h += t;
  return h;
}

// renderAssets が #assetList に入れる HTML（木は #assetTree に直接入れる）。
function assetFolderHtml(pieces) {
  const tree = document.getElementById('assetTree');
  if (tree) tree.innerHTML = assetTreeHtml();
  return assetTools.results(pieces) ?? assetContentHtml(pieces);
}

// 作成要求の受理と実際の追加は別のタイミング。/scene またはフォルダの木に
// 新しい名前が出てから保存先を表示する。失敗や同名の既存タイルでは移動しない。
let pendingAsset = null;
function newAssetLocation(kind, name) {
  if (kind === 'folder') return assetTree.dirs.has(name) ? assetParentOf(name) : null;
  if (kind === 'terrain') return isOpenTerrain(name) ? 'terrains' : null;
  const list = kind === 'event' ? eventAssets() : kind === 'formula' ? formulaAssets()
    : kind === 'prefab' ? sceneData.prefabs?.assets : sceneData.nodebeams;
  const asset = (list || []).find((a) => a.name === name);
  if (!asset) return null;
  if (asset.file) return assetParentOf(asset.file);
  // カテゴリから作ったローカルはその直下で選択し、「このシーン」からは移動しない。
  return assetNamedKindOf(assetFolder) === LIB_DIR[kind] ? LIB_DIR[kind] : ':scene';
}
function watchNewAsset(kind, name) {
  if (nodeEdOpen || newAssetLocation(kind, name) !== null) return;
  pendingAsset = { kind, name, until: Date.now() + 10000 };
}
function revealNewAsset() {
  if (!pendingAsset) return null;
  const {kind, name, until} = pendingAsset;
  if (Date.now() > until) { pendingAsset = null; return null; }
  const path = newAssetLocation(kind, name);
  if (path === null) return null;
  pendingAsset = null;
  selectAssetFolder(path);
  return {kind, name};
}
function highlightNewAsset({kind, name}) {
  const tile = Array.from(document.querySelectorAll('#assetList .asItem'))
    .find((el) => el.dataset[kind] === name);
  if (!tile) return;
  tile.classList.add('pick');
  document.querySelector('#assetTree .cur')?.scrollIntoView({block: 'nearest'});
  tile.scrollIntoView({block: 'nearest'});
}

// ---- フォルダの操作（サーバーが本当のファイルを動かす）-------------------------------
async function newAssetFolder(parent) {
  const raw = await uiPrompt('新しいフォルダの名前（英数字と _ -）。場所: assets/' + parent, 'new_folder',
                             { title: 'フォルダの作成' });
  if (raw === null) return;
  const name = String(raw).trim();
  if (!validNewAssetName(name)) return;
  watchNewAsset('folder', parent ? parent + '/' + name : name);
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
      // 種類ごとに作成先が違うので、メニューにも表示する。
      const kind = assetNamedKindOf(assetFolder);
      const NEW = {
        events: { label: '✨ 新しいイベント（グローバル）…', onClick: () => newEventAsset(true) },
        formulas: { label: '🧮 新しい計算式…', hint: 'ローカル', onClick: newFormulaAsset },
        prefabs: { label: '🧩 新しい（空の）プレハブ…', hint: 'ローカル', onClick: newPrefabAsset },
        nodebeams: { label: '🕸 新しい（空の）ノード＆ビーム構造…', hint: 'ローカル', onClick: newNodeBeamAsset },
        terrains: { label: '⛰ 新しいテレイン…', onClick: newTerrain },
      };
      showContextMenu(e, [
        { head: '📁 assets/' + assetFolder },
        { label: '📁 新しいフォルダ…', onClick: () => newAssetFolder(assetFolder) },
        NEW[kind] && { sep: true },
        kind === 'events' && { label: '✨ 新しいイベント（ローカル）…', onClick: () => newEventAsset(false) },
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
