#include "autogen/AiClients.h"

#include <nlohmann/json.hpp>

#include "autogen/HttpClient.h"

namespace wizengine {
namespace autogen {

namespace {

net::HttpOptions llmOptions(const AiConfig& cfg) {
    net::HttpOptions o;
    o.readTimeoutSec = cfg.llmTimeoutSec;
    o.caFile = cfg.caFile;
    return o;
}

net::Headers bearer(const std::string& key) {
    net::Headers h;
    if (!key.empty()) h.emplace_back("Authorization", "Bearer " + key);
    h.emplace_back("Accept", "application/json");
    return h;
}

// content は文字列か、部品の配列（[{type:"text", text}]）で返る実装がある。
std::string contentText(const nlohmann::json& content) {
    if (content.is_string()) return content.get<std::string>();
    std::string out;
    if (content.is_array()) {
        for (const auto& part : content) {
            if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                out += part["text"].get<std::string>();
            }
        }
    }
    return out;
}

}  // namespace

std::string apiErrorText(int status, const std::string& body) {
    std::string msg;
    const auto j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_object()) {
        if (j.contains("error")) {
            const auto& e = j["error"];
            if (e.is_object() && e.contains("message") && e["message"].is_string()) {
                msg = e["message"].get<std::string>();
            } else if (e.is_string()) {
                msg = e.get<std::string>();
            }
        }
        if (msg.empty() && j.contains("message") && j["message"].is_string()) {
            msg = j["message"].get<std::string>();
        }
    }
    if (msg.empty()) msg = body.substr(0, 200);
    return "HTTP " + std::to_string(status) + (msg.empty() ? "" : ": " + msg);
}

ChatResult chatComplete(const AiConfig& cfg, const std::vector<ChatMessage>& messages) {
    ChatResult out;
    nlohmann::json body;
    body["model"] = cfg.llmModel;
    body["stream"] = false;
    if (cfg.llmTemperature >= 0.0) body["temperature"] = cfg.llmTemperature;
    for (const auto& m : messages) {
        if (m.images.empty()) {
            body["messages"].push_back({{"role", m.role}, {"content", m.content}});
            continue;
        }
        // 画像付き: [{type:text}, {type:image_url, image_url:{url, detail}}...]
        // （OpenAI の形。Ollama など互換のサーバーも同じ形を受ける）。
        nlohmann::json parts = nlohmann::json::array();
        parts.push_back({{"type", "text"}, {"text", m.content}});
        for (const auto& url : m.images) {
            nlohmann::json img = {{"url", url}};
            if (!cfg.visionDetail.empty()) img["detail"] = cfg.visionDetail;
            parts.push_back({{"type", "image_url"}, {"image_url", img}});
        }
        body["messages"].push_back({{"role", m.role}, {"content", parts}});
    }
    const auto res = net::request("POST", net::joinUrl(cfg.llmUrl, "/chat/completions"),
                                  bearer(cfg.llmKey), body.dump(), "application/json",
                                  llmOptions(cfg));
    if (!res.error.empty()) {
        out.error = res.error;
        return out;
    }
    if (!res.ok()) {
        out.error = apiErrorText(res.status, res.body);
        return out;
    }
    const auto j = nlohmann::json::parse(res.body, nullptr, false);
    if (!j.is_object() || !j.contains("choices") || !j["choices"].is_array() ||
        j["choices"].empty()) {
        out.error = "unexpected response from chat/completions: " + res.body.substr(0, 200);
        return out;
    }
    const auto& choice = j["choices"][0];
    if (choice.contains("message") && choice["message"].is_object() &&
        choice["message"].contains("content")) {
        out.content = contentText(choice["message"]["content"]);
    }
    if (j.contains("usage") && j["usage"].is_object()) {
        const auto& u = j["usage"];
        if (u.contains("prompt_tokens") && u["prompt_tokens"].is_number())
            out.promptTokens = u["prompt_tokens"].get<long long>();
        if (u.contains("completion_tokens") && u["completion_tokens"].is_number())
            out.completionTokens = u["completion_tokens"].get<long long>();
    }
    if (out.content.empty()) {
        const std::string reason =
            choice.contains("finish_reason") && choice["finish_reason"].is_string()
                ? choice["finish_reason"].get<std::string>()
                : std::string("unknown");
        out.error = "the model returned no text (finish_reason " + reason + ")";
        return out;
    }
    out.ok = true;
    return out;
}

}  // namespace autogen
}  // namespace wizengine
