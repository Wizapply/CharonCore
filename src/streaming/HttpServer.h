#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace httplib {
class Server;
}

// Per-camera HTTP endpoint. Serves the browser control page, performs WebRTC
// signaling ("<prefix>/whep": browser POSTs an SDP offer, gets an SDP answer),
// and collects input commands ("<prefix>/input"). The render loop pulls
// queued input with drainCommands().
//
// An HttpServer no longer listens by itself: every camera is mounted under a
// path prefix ("/cam0", "/cam1", ...) on ONE shared HttpListener, so a single
// port carries all cameras. The web page uses relative URLs, so the same
// static files work under every prefix.
//
// Only ONE viewer per camera at a time. The first browser to negotiate owns
// the session and keeps it alive with "<prefix>/viewer/ping"; later browsers
// get HTTP 409 and show an error. The slot is freed by "<prefix>/viewer/leave"
// (sent on reload or close) or after kViewerTimeout without a ping.
class HttpServer {
public:
    // webRoot: directory of static files served at "<prefix>/" (which maps to
    // index.html). Read from disk per request, so editing the page and hitting
    // reload is enough - no rebuild. Missing files give a plain 404.
    explicit HttpServer(std::string webRoot = "web");
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    // Registers this camera's routes on the shared listener under `prefix`
    // (e.g. "/cam0" - no trailing slash). Called by HttpListener::mount.
    void registerRoutes(httplib::Server& srv, const std::string& prefix);

    // WebRTC signaling handler: given the browser's SDP offer, return the answer.
    void setOfferHandler(std::function<std::string(const std::string&)> handler);
    // Called when the active viewer goes away (explicit leave or timeout).
    void setViewerGoneHandler(std::function<void()> handler);
    // Supplies the JSON body served at "<prefix>/stats" (performance counters).
    void setStatsProvider(std::function<std::string()> provider);
    // "<prefix>/input" の応答の本文（JSON）。空を返せば "ok"。ドラッグ中は 1 秒に 60 回
    // 呼ばれるので軽く作る。
    void setInputReplyProvider(std::function<std::string()> provider);
    // Served at "<prefix>/scene": the hierarchy shown in the sidebar.
    void setSceneProvider(std::function<std::string()> provider);
    // Served at "<prefix>/scene.xml": シーンの中身そのもの（保存されるのと
    // 同じ MJCF 風の XML）。ブラウザで開けば、いま組んでいるシーンが
    // どういう文書になっているかがそのまま読める。
    void setSceneXmlProvider(std::function<std::string()> provider);
    // "<prefix>/assets/tree": アセットパネルのフォルダの木（JSON。scene/AssetFolders の
    // listTree）。ブラウザは /scene の assetTreeVersion が変わったときだけ読む。
    void setAssetTreeProvider(std::function<std::string()> provider);
    // "<prefix>/assets/preview?path=..."。閲覧できる種類とパスは提供側で制限する。
    using AssetPreviewProvider = std::function<bool(const std::string&, std::string&)>;
    void setAssetPreviewProvider(AssetPreviewProvider provider);
    // Served at "<prefix>/control?since=N": 制御器の記録（スコープ）の差分 JSON。
    // "<prefix>/control.csv?formula=名前": 1 つの制御器の記録を CSV で。
    // "<prefix>/control/values?formula=名前": その計算式のノードごとの今の値（JSON。ノード
    // エディタが見ている間だけ頼む = 頼まれた式は制御器がインタプリタで回す）。
    void setControlProviders(std::function<std::string(std::uint64_t)> samples,
                             std::function<std::string(const std::string&)> csv,
                             std::function<std::string(const std::string&)> values = {});

    // 計算式の道具（保存しない・シーンを書き換えない = どのページからでも）:
    //   GET  "<prefix>/formula/spec"  … 書き方の仕様（Markdown）
    //   POST "<prefix>/formula/check" … 本文 = 数式のテキスト → 検査の結果（JSON）
    //   POST "<prefix>/formula/run"   … 本文 = JSON → 試し回しの結果（JSON）
    //   GET  "<prefix>/formula/lib"            … 関数ファイルの一覧（JSON）
    //   GET  "<prefix>/formula/lib?name=lib/x" … その中身（テキスト）
    //   POST "<prefix>/formula/lib/check?name=" … 本文 = テキスト → 書く前の検査（JSON）
    //   POST "<prefix>/formula/lib?name="       … 本文 = テキスト → 書く（JSON。エディタカメラの
    //                                             ページだけ = main の handler が断る）
    // handler は (op = "spec" | "check" | "run" | "lib.list" | "lib.read" | "lib.check" |
    // "lib.write", name = ?name=, 本文) を受けて応答の本文を返す（中身は control/FormulaTools）。
    // 無ければ 503。
    using FormulaToolsHandler = std::function<std::string(
        const std::string& op, const std::string& name, const std::string& body)>;
    void setFormulaTools(FormulaToolsHandler handler);

    // "<prefix>/clip?file=audio/x.wav": assets/ の音のファイルをそのまま返す（Inspector の
    // ▶ 試聴だけが使う。シミュレート中の音はサーバーが作って WebRTC で送る）。root は assets/ のフォルダ、allowed がパスと拡張子の関所。
    void setClipSource(std::string root, std::function<bool(const std::string&)> allowed);

    // "POST <prefix>/upload?name=<ファイル名>&overwrite=1": 本文 = ファイルの中身そのもの
    // （アセットパネルの「📥 アセットを取込」）。handler は (名前, 上書き, 中身, status) を
    // 受けて JSON の応答を返す（status は既定 200、断るときに書き換える）。置き場の判定と
    // 書き込み・誰から受けるか（エディタカメラのページだけ）は handler 側。無ければ 503。
    using UploadHandler = std::function<std::string(const std::string& name, bool overwrite,
                                                    const std::string& body, int& status)>;
    void setUploadHandler(UploadHandler handler);

    // "POST <prefix>/table?name=<表の名前>&file=<ファイル名>": 本文 = CSV の中身。時系列の表
    // （<control><table>）のファイルを替える（制御盤の「CSV を選ぶ」）。handler は
    // (表, ファイル名, 中身, status) を受けて JSON の応答を返す。無ければ 503。
    using TableHandler = std::function<std::string(const std::string& table,
                                                   const std::string& file,
                                                   const std::string& body, int& status)>;
    void setTableHandler(TableHandler handler);

    // Charon Rocky との接続（中身は app/RockyLink、仕様は docs/dev/rocky-link.md）:
    //   GET  "<prefix>/link"   … この Core の素性（JSON）
    //   GET  "<prefix>/rocky"  … 設定した Rocky が動いているか（JSON）
    //   POST "<prefix>/append" … 本文 = 足す物の XML。If-Match に /scene.xml の ETag。
    //                            適用し終えてから結果（JSON）を返す。
    //                            ?replace=<名前>（繰り返せる）= その仮の箱と入れ替える
    using AppendHandler = std::function<std::string(
        const std::string& ifMatch, const std::vector<std::string>& replace,
        const std::string& xml, int& status)>;
    void setRockyLink(std::function<std::string()> link, std::function<std::string()> rocky,
                      AppendHandler append);

    // The page served at "<prefix>/" (default index.html). Window mode serves the
    // control panel (panel.html) there instead - it has no video to show.
    // Call before HttpListener::mount.
    void setIndexPage(std::string page) { indexPage_ = std::move(page); }

    // True while a browser holds the viewer session (used to idle the engine
    // when nobody is watching). Also expires a viewer that stopped pinging.
    bool hasViewer();

    // Returns and clears the commands received since the last call.
    std::vector<std::string> drainCommands();

private:
    // Frees the session if the owner stopped pinging. Caller holds viewerMutex_.
    // Returns true if a viewer was dropped (the handler is invoked by the caller
    // outside the lock).
    bool expireViewerLocked();

    std::string webRoot_;
    std::string indexPage_ = "index.html";

    std::mutex cmdMutex_;
    std::vector<std::string> commands_;

    std::mutex offerMutex_;
    std::function<std::string(const std::string&)> offerHandler_;
    std::function<void()> viewerGoneHandler_;
    std::function<std::string()> statsProvider_;
    std::function<std::string()> inputReplyProvider_;
    std::function<std::string()> sceneProvider_;
    std::function<std::string()> sceneXmlProvider_;
    std::function<std::string()> assetTreeProvider_;
    AssetPreviewProvider assetPreviewProvider_;
    std::function<std::string(std::uint64_t)> controlProvider_;
    std::function<std::string(const std::string&)> controlCsvProvider_;
    std::function<std::string(const std::string&)> controlValuesProvider_;
    FormulaToolsHandler formulaTools_;
    std::string clipRoot_;
    std::function<bool(const std::string&)> clipAllowed_;
    UploadHandler uploadHandler_;
    TableHandler tableHandler_;
    std::function<std::string()> linkProvider_;
    std::function<std::string()> rockyProvider_;
    AppendHandler appendHandler_;

    // Single-viewer session state.
    static constexpr std::chrono::seconds kViewerTimeout{6};
    std::mutex viewerMutex_;
    std::string viewerToken_;  // empty = nobody is watching
    std::chrono::steady_clock::time_point viewerLastSeen_{};
};

// The one listening socket all cameras share. mount() each camera under its
// prefix, then start(). "/" redirects to the first mounted camera.
class HttpListener {
public:
    // maxPayload: 受け付ける本文の上限（バイト。0 = cpp-httplib の既定）。アセットの
    // アップロードがいちばん大きい（assetupload::kMaxUploadBytes）。
    // localOnly: この PC の中からだけつなげる（127.0.0.1）。
    explicit HttpListener(int port, std::size_t maxPayload = 0, bool localOnly = false);
    ~HttpListener();

    HttpListener(const HttpListener&) = delete;
    HttpListener& operator=(const HttpListener&) = delete;

    void mount(HttpServer& camera, const std::string& prefix);
    void start();  // begin listening on a background thread
    void stop();
    int port() const { return port_; }

private:
    int port_;
    bool localOnly_ = false;
    std::string firstPrefix_;
    std::unique_ptr<httplib::Server> server_;
    std::thread thread_;
};
