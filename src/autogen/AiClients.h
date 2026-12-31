#pragma once

#include <string>
#include <vector>

#include "autogen/AiConfig.h"

// 外部 API の薄い口（同期・ワーカースレッド専用）。
//
//   chatComplete … OpenAI 互換の POST {llmUrl}/chat/completions。
//                  送るのは model と messages だけ（+ 指定時の temperature）。
//                  max_tokens / response_format は送らない - 提供元とモデルの
//                  世代で名前や可否が違い（max_completion_tokens 等）、送ると
//                  400 で落ちる組み合わせがあるため。
namespace wizengine {
namespace autogen {

struct ChatMessage {
    std::string role;  // "system" / "user" / "assistant"
    std::string content;
    // 添える画像（data URL = "data:image/jpeg;base64,..."）。空でなければ content を
    // OpenAI の部品の配列（text + image_url）で送る。画像を受けないモデルは 400 を返す。
    std::vector<std::string> images = {};
};

struct ChatResult {
    bool ok = false;
    std::string content;
    std::string error;  // 英語（ログに出る）
    long long promptTokens = 0;
    long long completionTokens = 0;
};

ChatResult chatComplete(const AiConfig& cfg, const std::vector<ChatMessage>& messages);

// HTTP の応答本文からエラー文を拾う（{"error":{"message"}} / {"message"} /
// {"error":"..."}）。拾えなければ本文の先頭 200 文字。
std::string apiErrorText(int status, const std::string& body);

}  // namespace autogen
}  // namespace wizengine
