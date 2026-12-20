// ページの中央に出すダイアログ（ブラウザ標準の alert / confirm / prompt の代わり）。
//
// 標準のダイアログは「127.0.0.1:8080 の内容」という見出しがブラウザの決めた位置に出て、
// 見た目も選べない。ここではページの中に自前の窓を出す:
//
//   await uiAlert('メッセージ');                         // → undefined
//   if (!(await uiConfirm('消しますか？'))) return;      // → true / false
//   const name = await uiPrompt('名前', '既定値');       // → 文字列 / null（キャンセル）
//
// 標準のものと違い処理は止まらない（Promise で答えを返す）ので、呼び手は async にして
// await する。答えの形（true / false、文字列 / null）は標準のものと同じにしてある。
//
// opts（どれも省略可）:
//   win     … 出す窓（制御盤の別窓など。省略 = このページ）。スタイルはその窓の文書へ入れる。
//   title   … 見出し（省略 = 種類ごとの既定）
//   ok      … OK ボタンの文字（confirm の「削除」など）
//   cancel  … キャンセルボタンの文字
//   danger  … OK ボタンを赤くする（取り消せない操作の確認）
//
// 同時に 2 つは出さない（後から頼まれたものは前のが閉じるまで待つ）。開いている間は
// キー操作を下（運転の W/A/S/D・Delete での削除・Esc で閉じる窓など）へ流さない:
// どの受け手も document / window のバブリングで聞いているので、窓の根で止める。
// Enter = OK（prompt は欄の中でも）、Esc = キャンセル、外側のクリックは何もしない
// （打ちかけの名前が消えないように）。

(function () {
  'use strict';

  const CSS = `
.wzdlg-back {
  position: fixed; inset: 0; z-index: 2147483000;
  display: flex; align-items: center; justify-content: center;
  background: rgba(13,15,19,.55);
  font-family: system-ui, sans-serif;
}
@supports ((backdrop-filter: blur(1px)) or (-webkit-backdrop-filter: blur(1px))) {
  .wzdlg-back {
    background: rgba(13,15,19,.35);
    -webkit-backdrop-filter: blur(6px); backdrop-filter: blur(6px);
  }
}
.wzdlg-win {
  box-sizing: border-box;
  width: min(480px, calc(100vw - 32px)); max-height: calc(100vh - 32px);
  display: flex; flex-direction: column; overflow: hidden;
  background: rgba(24,26,32,.98); color: #e8e8e8;
  border: 1px solid #3a3d45; border-radius: 12px;
  box-shadow: 0 18px 60px rgba(0,0,0,.6);
  animation: wzdlg-in .12s ease-out;
}
@keyframes wzdlg-in {
  from { opacity: 0; transform: translateY(6px) scale(.98); }
  to   { opacity: 1; transform: none; }
}
.wzdlg-title {
  margin: 0; padding: 16px 20px 0; font-size: 15px; font-weight: 600; color: #f1f2f4;
}
.wzdlg-msg {
  margin: 0; padding: 10px 20px 4px; font-size: 14px; line-height: 1.6;
  color: #c9ccd2; white-space: pre-wrap; overflow-wrap: anywhere; overflow-y: auto;
}
.wzdlg-input {
  box-sizing: border-box; display: block;
  margin: 10px 20px 2px; width: calc(100% - 40px);
  padding: 8px 10px; font: inherit; font-size: 14px;
  background: #15171c; color: #f1f2f4;
  border: 1px solid #4a4e58; border-radius: 6px; outline: none;
}
.wzdlg-input:focus { border-color: #e0762e; box-shadow: 0 0 0 2px rgba(224,118,46,.25); }
.wzdlg-btns {
  display: flex; justify-content: flex-end; gap: 8px; padding: 16px 20px 18px;
}
.wzdlg-btn {
  margin: 0; padding: 8px 18px; min-width: 88px;
  font: inherit; font-size: 14px; font-weight: 600;
  border: 0; border-radius: 6px; cursor: pointer;
  background: #3a3f49; color: #e8e8e8;
}
.wzdlg-btn:hover { background: #474d59; }
.wzdlg-btn.ok { background: #e0762e; color: #fff; }
.wzdlg-btn.ok:hover { background: #f08a45; }
.wzdlg-btn.danger { background: #c0392b; color: #fff; }
.wzdlg-btn.danger:hover { background: #d64a3b; }
.wzdlg-btn:focus-visible { outline: 2px solid #f1f2f4; outline-offset: 2px; }
`;

  function ensureStyle(doc) {
    if (doc.getElementById('wzdlg-style')) return;
    const st = doc.createElement('style');
    st.id = 'wzdlg-style';
    st.textContent = CSS;
    (doc.head || doc.documentElement).appendChild(st);
  }

  // 1 つずつ順に出す。
  let chain = Promise.resolve();

  function open(kind, message, def, opts) {
    opts = opts || {};
    const run = () => new Promise((resolve) => {
      const w = opts.win && opts.win.document ? opts.win : window;
      const doc = w.document;
      ensureStyle(doc);

      const prevFocus = doc.activeElement;
      const back = doc.createElement('div');
      back.className = 'wzdlg-back';
      const win = doc.createElement('div');
      win.className = 'wzdlg-win';
      win.setAttribute('role', kind === 'alert' ? 'alertdialog' : 'dialog');
      win.setAttribute('aria-modal', 'true');

      const titleText = opts.title ||
        (kind === 'confirm' ? '確認' : kind === 'prompt' ? '入力' : 'お知らせ');
      const h = doc.createElement('h2');
      h.className = 'wzdlg-title';
      h.textContent = titleText;
      win.appendChild(h);

      if (message) {
        const p = doc.createElement('p');
        p.className = 'wzdlg-msg';
        p.textContent = String(message);
        win.appendChild(p);
      }

      let input = null;
      if (kind === 'prompt') {
        input = doc.createElement('input');
        input.className = 'wzdlg-input';
        input.type = 'text';
        input.value = def == null ? '' : String(def);
        input.spellcheck = false;
        input.autocomplete = 'off';
        win.appendChild(input);
      }

      const btns = doc.createElement('div');
      btns.className = 'wzdlg-btns';
      let cancelBtn = null;
      if (kind !== 'alert') {
        cancelBtn = doc.createElement('button');
        cancelBtn.type = 'button';
        cancelBtn.className = 'wzdlg-btn';
        cancelBtn.textContent = opts.cancel || 'キャンセル';
        btns.appendChild(cancelBtn);
      }
      const okBtn = doc.createElement('button');
      okBtn.type = 'button';
      okBtn.className = 'wzdlg-btn ' + (opts.danger ? 'danger' : 'ok');
      okBtn.textContent = opts.ok || 'OK';
      btns.appendChild(okBtn);
      win.appendChild(btns);

      back.appendChild(win);
      // フルスクリーン中はその要素の中でないと見えない。
      (doc.fullscreenElement || doc.body || doc.documentElement).appendChild(back);

      let done = false;
      const finish = (answer) => {
        if (done) return;
        done = true;
        back.remove();
        if (prevFocus && typeof prevFocus.focus === 'function' && doc.contains(prevFocus)) {
          try { prevFocus.focus({ preventScroll: true }); } catch (_) { /* 何もしない */ }
        }
        resolve(answer);
      };
      const accept = () => finish(kind === 'prompt' ? input.value :
                                  kind === 'confirm' ? true : undefined);
      const reject = () => finish(kind === 'prompt' ? null :
                                  kind === 'confirm' ? false : undefined);

      okBtn.addEventListener('click', accept);
      if (cancelBtn) cancelBtn.addEventListener('click', reject);

      // キーは窓の根で受けて下へ流さない（運転・Delete・Esc で閉じる窓など）。
      const onKey = (e) => {
        e.stopPropagation();
        if (e.type !== 'keydown' || e.isComposing) return;
        if (e.key === 'Escape') { e.preventDefault(); reject(); return; }
        if (e.key === 'Enter') {
          // ボタンに焦点があれば、そのボタンの既定の動き（クリック）に任せる。
          if (e.target === cancelBtn) return;
          e.preventDefault();
          accept();
          return;
        }
        if (e.key === 'Tab') {
          // 焦点を窓の中で回す。
          const items = [input, cancelBtn, okBtn].filter(Boolean);
          const i = items.indexOf(doc.activeElement);
          const next = e.shiftKey ? (i <= 0 ? items.length - 1 : i - 1)
                                  : (i < 0 || i === items.length - 1 ? 0 : i + 1);
          e.preventDefault();
          items[next].focus();
        }
      };
      back.addEventListener('keydown', onKey);
      back.addEventListener('keyup', (e) => e.stopPropagation());
      back.addEventListener('keypress', (e) => e.stopPropagation());
      // 下の映像・パネルへマウスを渡さない（外側のクリックでは閉じない）。
      back.addEventListener('pointerdown', (e) => {
        e.stopPropagation();
        if (e.target === back) {
          e.preventDefault();
          (input || okBtn).focus();
        }
      });
      back.addEventListener('wheel', (e) => e.stopPropagation());
      back.addEventListener('contextmenu', (e) => { e.preventDefault(); e.stopPropagation(); });

      if (input) {
        input.focus();
        input.select();
      } else {
        okBtn.focus();
      }
    });
    const p = chain.then(run, run);
    chain = p.catch(() => {});
    return p;
  }

  window.uiAlert = (message, opts) => open('alert', message, null, opts);
  window.uiConfirm = (message, opts) => open('confirm', message, null, opts);
  window.uiPrompt = (message, def, opts) => open('prompt', message, def, opts);
  // 何か開いているか（Delete での削除など、ダイアログ中に効かせたくない操作が見る）。
  window.uiDialogOpen = (win) => !!((win || window).document.querySelector('.wzdlg-back'));
})();
