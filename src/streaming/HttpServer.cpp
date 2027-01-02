#include "streaming/HttpServer.h"

#include "core/Ascii.h"
#include "core/Log.h"
#include "core/TextHash.h"

#include <httplib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <utility>

namespace {

// Content type from the file extension, so the browser knows what it got.
std::string mimeForPath(const std::string& path) {
    const auto dot = path.find_last_of('.');
    const std::string ext =
        wizengine::toLowerAscii((dot == std::string::npos) ? "" : path.substr(dot + 1));
    if (ext == "html" || ext == "htm") return "text/html; charset=utf-8";
    if (ext == "js") return "text/javascript; charset=utf-8";
    if (ext == "css") return "text/css; charset=utf-8";
    if (ext == "json") return "application/json";
    if (ext == "png") return "image/png";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "gif") return "image/gif";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "ico") return "image/x-icon";
    if (ext == "wav") return "audio/wav";
    if (ext == "ogg") return "audio/ogg";
    if (ext == "mp3") return "audio/mpeg";
    if (ext == "flac") return "audio/flac";
    if (ext == "m4a" || ext == "aac") return "audio/mp4";
    if (ext == "opus") return "audio/ogg";
    if (ext == "webm") return "audio/webm";
    return "application/octet-stream";
}

// Reads a file under root. Returns false when missing or when the path tries
// to escape the web root. `resolved` reports the file actually opened - the
// caller needs it for the content type, since "/" carries no extension and
// would otherwise be served as a download instead of a page.
bool readWebFile(const std::string& root, std::string rel, std::string& out,
                 std::string& resolved, const std::string& indexPage) {
    if (rel.empty() || rel == "/") rel = "/" + indexPage;
    if (rel.find("..") != std::string::npos) return false;
    std::ifstream in(root + rel, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in),
               std::istreambuf_iterator<char>());
    resolved = rel;
    return true;
}

// Tokens arrive as a request body (sendBeacon can't set headers), so trim.
std::string trimmed(const std::string& s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}
}  // namespace

constexpr std::chrono::seconds HttpServer::kViewerTimeout;

HttpListener::HttpListener(int port, std::size_t maxPayload, bool localOnly)
    : port_(port), localOnly_(localOnly), server_(std::make_unique<httplib::Server>()) {
    if (maxPayload > 0) server_->set_payload_max_length(maxPayload);
    // 大きなファイルのアップロードが途中で切れないように、読みの待ちを延ばす
    // （既定 5 秒は 1 回の読みの待ちなので、普通の回線なら十分だが余裕を持たせる）。
    server_->set_read_timeout(30, 0);
}

HttpListener::~HttpListener() { stop(); }

void HttpListener::mount(HttpServer& camera, const std::string& prefix) {
    camera.registerRoutes(*server_, prefix);
    if (firstPrefix_.empty()) firstPrefix_ = prefix;
}

void HttpListener::start() {
    // "/" lands on the first camera - the page itself never links to "/",
    // so a plain redirect is all the root needs to do.
    if (!firstPrefix_.empty()) {
        const std::string target = firstPrefix_ + "/";
        server_->Get("/", [target](const httplib::Request&,
                                   httplib::Response& res) {
            res.status = 302;
            res.set_header("Location", target);
        });
    }
    thread_ = std::thread([this] {
        if (!server_->listen(localOnly_ ? "127.0.0.1" : "0.0.0.0", port_)) {
            LOGE("http", "listen on port %d ended with an error (is the port in use?)", port_);
        }
    });
    // listen が走り出す（か、bind に失敗して終わる）まで待つ。待たないと、直後の stop() が
    // 「まだ走っていない」で空振りし、その後に始まった listen を join が永久に待つ。
    server_->wait_until_ready();
}

void HttpListener::stop() {
    if (server_) server_->stop();
    if (thread_.joinable()) thread_.join();
}

HttpServer::HttpServer(std::string webRoot) : webRoot_(std::move(webRoot)) {}

void HttpServer::registerRoutes(httplib::Server& srv,
                                const std::string& prefix) {
    // "/cam0" (no trailing slash) redirects to "/cam0/": the page uses
    // RELATIVE fetch URLs ("whep", "stats", ...), which only resolve inside
    // the camera's path when the document URL ends with the slash.
    srv.Get(prefix, [prefix](const httplib::Request&, httplib::Response& res) {
        res.status = 301;
        res.set_header("Location", prefix + "/");
    });

    // Static files: "/" -> web/index.html, plus anything else under web/.
    // Read per request so page edits need only a browser reload.
    auto serveStatic = [this, prefix](const httplib::Request& req,
                                      httplib::Response& res) {
        // "/cam0/style.css" -> "/style.css" under the web root.
        std::string body, resolved;
        if (!readWebFile(webRoot_, req.path.substr(prefix.size()), body,
                         resolved, indexPage_)) {
            res.status = 404;
            res.set_content("not found", "text/plain");
            return;
        }
        res.set_header("Cache-Control", "no-store, no-cache, must-revalidate");
        res.set_content(body, mimeForPath(resolved).c_str());
    };
    srv.Get(prefix + "/", serveStatic);
    srv.Get(prefix + R"(/(favicon\.ico|.*\.(?:html|js|css|png|svg|jpg|jpeg|gif|ico|json)))",
                 serveStatic);

    // WebRTC signaling (WHEP-style): body is the browser's SDP offer, the
    // response is the SDP answer. Rejected with 409 while another browser owns
    // the session.
    srv.Post(prefix + "/whep", [this](const httplib::Request& req,
                                  httplib::Response& res) {
        const std::string token = trimmed(req.get_header_value("X-Viewer-Token"));
        if (token.empty()) {
            res.status = 400;
            res.set_content("missing viewer token", "text/plain");
            return;
        }

        bool dropped = false;
        {
            std::lock_guard<std::mutex> lock(viewerMutex_);
            dropped = expireViewerLocked();
            if (!viewerToken_.empty() && viewerToken_ != token) {
                res.status = 409;  // someone else is watching
                res.set_content("another viewer is connected", "text/plain");
                return;
            }
            viewerToken_ = token;
            viewerLastSeen_ = std::chrono::steady_clock::now();
        }
        if (dropped) {
            std::function<void()> gone;
            {
                std::lock_guard<std::mutex> lock(offerMutex_);
                gone = viewerGoneHandler_;
            }
            if (gone) gone();
        }

        std::function<std::string(const std::string&)> handler;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            handler = offerHandler_;
        }
        if (!handler) {
            res.status = 503;
            return;
        }
        const std::string answer = handler(req.body);
        if (answer.empty()) {
            // Negotiation failed - free the slot so the next attempt can retry.
            {
                std::lock_guard<std::mutex> lock(viewerMutex_);
                if (viewerToken_ == token) viewerToken_.clear();
            }
            // 作りかけの回線（エンコーダ・webrtcbin）も畳む。トークンを消した後は
            // 視聴者の離脱として知らされないので、次の offer まで残り続けていた。
            std::function<void()> gone;
            {
                std::lock_guard<std::mutex> lock(offerMutex_);
                gone = viewerGoneHandler_;
            }
            if (gone) gone();
            res.status = 500;
            return;
        }
        res.set_content(answer, "application/sdp");
    });

    // Heartbeat from the active viewer; body is its token.
    srv.Post(prefix + "/viewer/ping", [this](const httplib::Request& req,
                                         httplib::Response& res) {
        const std::string token = trimmed(req.body);
        std::lock_guard<std::mutex> lock(viewerMutex_);
        expireViewerLocked();
        if (viewerToken_.empty() || viewerToken_ != token) {
            res.status = 409;
            return;
        }
        viewerLastSeen_ = std::chrono::steady_clock::now();
        res.set_content("ok", "text/plain");
    });

    // Sent on reload/close (navigator.sendBeacon); body is the token.
    srv.Post(prefix + "/viewer/leave", [this](const httplib::Request& req,
                                          httplib::Response& res) {
        const std::string token = trimmed(req.body);
        bool released = false;
        {
            std::lock_guard<std::mutex> lock(viewerMutex_);
            if (!viewerToken_.empty() && viewerToken_ == token) {
                viewerToken_.clear();
                released = true;
            }
        }
        if (released) {
            std::function<void()> gone;
            {
                std::lock_guard<std::mutex> lock(offerMutex_);
                gone = viewerGoneHandler_;
            }
            if (gone) gone();
        }
        res.set_content("ok", "text/plain");
    });

    // Scene hierarchy for the sidebar. Copy the provider under the lock, then
    // call it outside - same pattern as /stats, so a slow provider never
    // blocks whoever is swapping it.
    srv.Get(prefix + "/scene", [this](const httplib::Request&,
                                  httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = sceneProvider_;
        }
        res.set_content(provider ? provider() : "{}", "application/json");
    });

    // アセットパネルのフォルダの木（JSON）。
    srv.Get(prefix + "/assets/tree", [this](const httplib::Request&, httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = assetTreeProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(), "application/json");
    });

    srv.Get(prefix + "/assets/preview", [this](const httplib::Request& req, httplib::Response& res) {
        AssetPreviewProvider provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = assetPreviewProvider_;
        }
        std::string text;
        if (!provider || !provider(req.get_param_value("path"), text)) {
            res.status = 404;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Content-Type-Options", "nosniff");
        res.set_content(text, "application/json");
    });

    // シーン文書（XML）。保存ファイルと同じ中身を、保存せずに読む口。
    srv.Get(prefix + "/scene.xml", [this](const httplib::Request&,
                                          httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = sceneXmlProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        const std::string xml = provider();
        // 中身の版。POST <prefix>/append の If-Match に渡す。
        res.set_header("ETag", "\"" + wizengine::fnv1aHex(xml) + "\"");
        // text/xml にしておくとブラウザがそのまま整形して見せる。
        res.set_content(xml, "text/xml; charset=utf-8");
    });

    // Charon Rocky との接続（app/RockyLink）。
    srv.Get(prefix + "/link", [this](const httplib::Request&, httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = linkProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(), "application/json");
    });
    srv.Get(prefix + "/rocky", [this](const httplib::Request&, httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = rockyProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(), "application/json");
    });
    srv.Post(prefix + "/append", [this](const httplib::Request& req, httplib::Response& res) {
        AppendHandler handler;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            handler = appendHandler_;
        }
        if (!handler) {
            res.status = 503;
            return;
        }
        int status = 200;
        std::vector<std::string> replace;
        for (std::size_t i = 0; i < req.get_param_value_count("replace"); ++i) {
            replace.push_back(req.get_param_value("replace", i));
        }
        const std::string reply =
            handler(req.get_header_value("If-Match"), replace, req.body, status);
        res.status = status;
        res.set_header("Cache-Control", "no-store");
        res.set_content(reply, "application/json");
    });

    // 制御器の記録（スコープ）。since より後の行だけ返す = ブラウザは差分を
    // 積むだけで済む。
    srv.Get(prefix + "/control", [this](const httplib::Request& req,
                                        httplib::Response& res) {
        std::function<std::string(std::uint64_t)> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = controlProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        std::uint64_t since = 0;
        if (req.has_param("since")) {
            // 数字以外は 0（/input と同じく、届く値を信じない）。
            const std::string v = req.get_param_value("since");
            for (const char c : v) {
                if (c < '0' || c > '9') break;
                since = since * 10 + std::uint64_t(c - '0');
                if (since > (std::uint64_t(1) << 60)) break;
            }
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(since), "application/json");
    });
    srv.Get(prefix + "/control/values", [this](const httplib::Request& req,
                                               httplib::Response& res) {
        std::function<std::string(const std::string&)> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = controlValuesProvider_;
        }
        const std::string formula =
            req.has_param("formula") ? req.get_param_value("formula") : std::string();
        if (!provider || formula.empty() || formula.size() > 128) {
            res.status = provider ? 400 : 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(formula), "application/json");
    });
    srv.Get(prefix + "/control.csv", [this](const httplib::Request& req,
                                            httplib::Response& res) {
        std::function<std::string(const std::string&)> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = controlCsvProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        const std::string formula =
            req.has_param("formula") ? req.get_param_value("formula") : std::string();
        const std::string csv = provider(formula);
        if (csv.empty()) {
            res.status = 404;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_header("Content-Disposition",
                       "attachment; filename=\"" +
                           (formula.empty() ? std::string("control") : formula) + ".csv\"");
        res.set_content(csv, "text/csv; charset=utf-8");
    });

    // 計算式の道具（仕様・検査・試し回し）。どれも保存しないので、どのページからでも。
    auto formulaTool = [this](const std::string& op, const std::string& name,
                              const std::string& body, httplib::Response& res, const char* type) {
        FormulaToolsHandler handler;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            handler = formulaTools_;
        }
        if (!handler) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(handler(op, name, body), type);
    };
    srv.Get(prefix + "/formula/spec", [formulaTool](const httplib::Request&, httplib::Response& res) {
        formulaTool("spec", "", "", res, "text/plain; charset=utf-8");  // Markdown（ブラウザでそのまま読めるように text/plain）
    });
    srv.Post(prefix + "/formula/check", [formulaTool](const httplib::Request& req,
                                                      httplib::Response& res) {
        formulaTool("check", "", req.body, res, "application/json");
    });
    srv.Post(prefix + "/formula/run", [formulaTool](const httplib::Request& req,
                                                    httplib::Response& res) {
        formulaTool("run", "", req.body, res, "application/json");
    });
    srv.Get(prefix + "/formula/lib", [formulaTool](const httplib::Request& req,
                                                   httplib::Response& res) {
        if (req.has_param("name")) {
            formulaTool("lib.read", req.get_param_value("name"), "", res, "text/plain; charset=utf-8");
        } else {
            formulaTool("lib.list", "", "", res, "application/json");
        }
    });
    srv.Post(prefix + "/formula/lib/check", [formulaTool](const httplib::Request& req,
                                                          httplib::Response& res) {
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        formulaTool("lib.check", name, req.body, res, "application/json");
    });
    srv.Post(prefix + "/formula/lib", [formulaTool](const httplib::Request& req,
                                                    httplib::Response& res) {
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        formulaTool("lib.write", name, req.body, res, "application/json");
    });

    // 音のファイル（assets/ の下だけ。パスの関所は setClipSource の allowed）。
    srv.Get(prefix + "/clip", [this](const httplib::Request& req, httplib::Response& res) {
        std::string root;
        std::function<bool(const std::string&)> allowed;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            root = clipRoot_;
            allowed = clipAllowed_;
        }
        const std::string file = req.has_param("file") ? req.get_param_value("file") : "";
        if (root.empty() || !allowed || file.empty() || !allowed(file)) {
            res.status = 404;
            res.set_content("not found", "text/plain");
            return;
        }
        std::ifstream in(root + "/" + file, std::ios::binary);
        if (!in) {
            res.status = 404;
            res.set_content("not found", "text/plain");
            return;
        }
        std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // 中身はファイルの差し替えで変わりうるので、毎回確かめさせる（ブラウザは復号した
        // 音を自分で覚えている = 同じクリップを何度も取りには来ない）。
        res.set_header("Cache-Control", "no-cache");
        res.set_content(body, mimeForPath(file).c_str());
    });

    // アセットの取込（本文 = ファイルの中身）。置き場の判定・書き込み・誰から受けるかは
    // handler（main が Scene とつなぐ）。
    srv.Post(prefix + "/upload", [this](const httplib::Request& req, httplib::Response& res) {
        UploadHandler handler;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            handler = uploadHandler_;
        }
        if (!handler) {
            res.status = 503;
            res.set_content("{\"error\":\"upload is not available\"}", "application/json");
            return;
        }
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        const bool overwrite =
            req.has_param("overwrite") && req.get_param_value("overwrite") == "1";
        int status = 200;
        const std::string reply = handler(name, overwrite, req.body, status);
        res.status = status;
        res.set_header("Cache-Control", "no-store");
        res.set_content(reply, "application/json");
    });

    // 時系列の表（CSV）の差し替え（本文 = CSV の中身）。確かめ・置き場は handler。
    srv.Post(prefix + "/table", [this](const httplib::Request& req, httplib::Response& res) {
        TableHandler handler;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            handler = tableHandler_;
        }
        if (!handler) {
            res.status = 503;
            res.set_content("{\"error\":\"table upload is not available\"}", "application/json");
            return;
        }
        const std::string name = req.has_param("name") ? req.get_param_value("name") : "";
        const std::string file = req.has_param("file") ? req.get_param_value("file") : "";
        int status = 200;
        const std::string reply = handler(name, file, req.body, status);
        res.status = status;
        res.set_header("Cache-Control", "no-store");
        res.set_content(reply, "application/json");
    });

    // Performance counters for the browser overlay.
    srv.Get(prefix + "/stats", [this](const httplib::Request&, httplib::Response& res) {
        std::function<std::string()> provider;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            provider = statsProvider_;
        }
        if (!provider) {
            res.status = 503;
            return;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_content(provider(), "application/json");
    });

    // Input command (button press / key), JSON body.
    srv.Post(prefix + "/input",
                  [this](const httplib::Request& req, httplib::Response& res) {
                      {
                          std::lock_guard<std::mutex> lock(cmdMutex_);
                          commands_.push_back(req.body);
                      }
                      std::function<std::string()> provider;
                      {
                          std::lock_guard<std::mutex> lock(offerMutex_);
                          provider = inputReplyProvider_;
                      }
                      const std::string reply = provider ? provider() : std::string();
                      if (reply.empty()) res.set_content("ok", "text/plain");
                      else res.set_content(reply, "application/json");
                  });
}

HttpServer::~HttpServer() = default;

bool HttpServer::expireViewerLocked() {
    if (viewerToken_.empty()) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now - viewerLastSeen_ < kViewerTimeout) return false;
    viewerToken_.clear();
    return true;
}

bool HttpServer::hasViewer() {
    bool dropped = false;
    bool present = false;
    {
        std::lock_guard<std::mutex> lock(viewerMutex_);
        dropped = expireViewerLocked();
        present = !viewerToken_.empty();
    }
    if (dropped) {
        std::function<void()> gone;
        {
            std::lock_guard<std::mutex> lock(offerMutex_);
            gone = viewerGoneHandler_;
        }
        if (gone) gone();
    }
    return present;
}

void HttpServer::setOfferHandler(
    std::function<std::string(const std::string&)> handler) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    offerHandler_ = std::move(handler);
}

void HttpServer::setViewerGoneHandler(std::function<void()> handler) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    viewerGoneHandler_ = std::move(handler);
}

void HttpServer::setStatsProvider(std::function<std::string()> provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    statsProvider_ = std::move(provider);
}

void HttpServer::setInputReplyProvider(std::function<std::string()> provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    inputReplyProvider_ = std::move(provider);
}

void HttpServer::setRockyLink(std::function<std::string()> link,
                              std::function<std::string()> rocky, AppendHandler append) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    linkProvider_ = std::move(link);
    rockyProvider_ = std::move(rocky);
    appendHandler_ = std::move(append);
}

void HttpServer::setSceneProvider(std::function<std::string()> provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    sceneProvider_ = std::move(provider);
}

void HttpServer::setAssetTreeProvider(std::function<std::string()> provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    assetTreeProvider_ = std::move(provider);
}

void HttpServer::setAssetPreviewProvider(AssetPreviewProvider provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    assetPreviewProvider_ = std::move(provider);
}

void HttpServer::setSceneXmlProvider(std::function<std::string()> provider) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    sceneXmlProvider_ = std::move(provider);
}

void HttpServer::setControlProviders(
    std::function<std::string(std::uint64_t)> samples,
    std::function<std::string(const std::string&)> csv,
    std::function<std::string(const std::string&)> values) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    controlProvider_ = std::move(samples);
    controlCsvProvider_ = std::move(csv);
    controlValuesProvider_ = std::move(values);
}

void HttpServer::setFormulaTools(FormulaToolsHandler handler) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    formulaTools_ = std::move(handler);
}

void HttpServer::setClipSource(std::string root,
                               std::function<bool(const std::string&)> allowed) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    clipRoot_ = std::move(root);
    clipAllowed_ = std::move(allowed);
}

void HttpServer::setUploadHandler(UploadHandler handler) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    uploadHandler_ = std::move(handler);
}

void HttpServer::setTableHandler(TableHandler handler) {
    std::lock_guard<std::mutex> lock(offerMutex_);
    tableHandler_ = std::move(handler);
}

std::vector<std::string> HttpServer::drainCommands() {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    std::vector<std::string> out;
    out.swap(commands_);
    return out;
}
