// ツールの一覧（右サイドバー。index.html の #toolSidebar）。映像ヘッダーの「🧰 ツール」が開け閉めする。
// 中身は index.html の .toolItem（1 つのツール = 1 つのボタン）で、使えるかどうかはツールごとの
// スクリプトが hidden と .toolState に書く（今は rocky.js だけ）。同じ場所に出る AI アシスタント
// （autogen.js）とは、どちらか片方だけを開く。
  function setToolsOpen(open) {
    if (open) closeAiGen();
    document.getElementById('toolSidebar').hidden = !open;
    document.getElementById('toolResize').hidden = !open;
    document.getElementById('vhTools').classList.toggle('on', open);
  }
  function closeTools() { setToolsOpen(false); }
  function toggleTools() { setToolsOpen(document.getElementById('toolSidebar').hidden); }

  // 幅のつまみ（app.js の makeSplitter。AI アシスタントとは別の幅を覚える）。
  makeSplitter(document.getElementById('toolResize'), {
    vertical: true, invert: true, varName: '--tool-width', fallback: 270,
    min: 210, max: () => Math.min(720, window.innerWidth - 320)
  });

  // 使えるツールが 1 つも無ければ、ヘッダーのボタンごと出さない。
  function renderToolsButton() {
    const none = !document.querySelector('#toolSidebar .toolItem:not([hidden])');
    document.getElementById('vhTools').hidden = none;
    if (none) closeTools();
  }