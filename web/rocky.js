// Charon Rocky（部品と機構の設計。別のポートで動く別のプログラム）への入口。
// ツールの一覧（tools.js）の「Charon Rocky：3D設計」。相手が動いているかは Core のサーバーが確かめる
// （GET rocky。ブラウザから直接つなぐと、よそのサーバーの許可の設定が要るため）。
// Rocky の部品を選んでいれば、その設計を開く。AI アシスタント（autogen.js）も、モデルが
// 要るときの案内にここの openRocky と rockyState を使う。仮の箱から開くときは、作ってほしい物の
// 説明と箱の名前を渡す（Rocky が寸法を読み取り、できた部品を箱と入れ替える）。
(function () {
  const btn = document.getElementById('toolRocky');
  let state = { url: '', online: false };
  let known = false;  // 1 度でも答えを受け取ったか

  const loopback = (host) => /^(localhost|127\.\d+\.\d+\.\d+|\[::1\])$/i.test(host);

  // Rocky が置いたモデルの名前は rocky_<設計>_v<版>_<中身の印>。
  function selectedDesign() {
    const s = sceneData && sceneData.selected;
    const m = /^rocky_([a-z0-9_-]+)_v(\d+)_[0-9a-f]{8}$/.exec((s && s.mesh) || '');
    return m ? '#design=' + encodeURIComponent(m[1]) + '&v=' + m[2] : '';
  }

  async function refresh() {
    try {
      const r = await fetch('rocky');
      if (!r.ok) return;
      state = await r.json();
      known = true;
    } catch (e) { return; }  // Core 自体が止まっている（他の表示が知らせる）
    btn.hidden = !state.url;  // rocky.url が空 = 使わない
    renderToolsButton();
    btn.classList.toggle('on', state.online);
    btn.querySelector('.toolState').textContent = state.online ? '起動しています' : '起動していません';
    btn.title = state.online
      ? 'Charon Rocky ' + (state.version || '') + ' を開く（Rocky の部品を選んでいればその設計）'
      : 'Charon Rocky は起動していません（' + state.url + '）';
  }

  // {url, online, version, known}。known が false の間は、まだ確かめていない。
  window.rockyState = () => Object.assign({ known: known }, state);

  // want = { text: 作ってほしい物の説明, boxes: 仮の箱の名前の配列 }。無ければ画面を開くだけ。
  window.openRocky = async function (want) {
    if (!state.online) await refresh();
    if (!state.url) {
      uiAlert('Charon Rocky の接続先が設定されていません。\n' +
              'config.json の rocky.url に書いて、Core を起動し直してください。');
      return;
    }
    if (!state.online) {
      uiAlert('Charon Rocky につながりません（' + state.url + '）。\n' +
              'Rocky を起動してから、もう一度押してください。\n' +
              '接続先は config.json の rocky.url で変えられます。');
      return;
    }
    // rocky.url は Core の PC から見た住所。別の PC のブラウザからは開けない。
    if (loopback(new URL(state.url).hostname) && !loopback(location.hostname)) {
      uiAlert('Rocky は Core と同じ PC のブラウザからだけ開けます（' + state.url + '）。');
      return;
    }
    let hash = selectedDesign();
    if (want) {
      const q = new URLSearchParams([['request', want.text]].concat(want.boxes.map((b) => ['box', b])));
      hash = '#' + q.toString();
    }
    window.open(state.url.replace(/\/+$/, '') + '/' + hash, 'charonRocky');
  };

  refresh();
  setInterval(() => { if (!document.hidden) refresh(); }, 15000);
})();
