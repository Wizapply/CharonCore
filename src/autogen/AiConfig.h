#pragma once

#include <cstddef>
#include <string>

// AI によるシーン自動構築（src/autogen/）の接続設定。
//
// どの API にどのモデルでつなぐかはシーンの中身ではなく**実行環境の設定**
// なので、起動設定 config.json の "ai" 節が持つ（app/AppConfig が読んで
// ここへ詰める。キーの一覧と既定値は同梱の config.json）:
//
//   "ai": {
//     "llm":   { "url", "model", "apiKey", "temperature", "timeoutSec",
//                "repairs", "maxSceneKB" },      ... OpenAI 互換 Chat Completions
//     "vision": { "rounds", "width", "detail", "quality" },
//     "history": 10,
//                                                ... 適用したシーンの画像で見直す往復
//                                                   （OpenAI / Ollama / LM Studio /
//                                                   vLLM / llama.cpp server など）
//     "caFile", "generatedDir"
//   }
//
// 3D モデルを作る API の設定は無い（モデルや部品は Charon Rocky で作る。
// 接続先は "rocky" 節 = docs/dev/rocky-link.md）。
//
// **API キー**は config.json の apiKey に書くか、空のままにして環境変数で
// 渡す（WIZ_LLM_API_KEY → OPENAI_API_KEY の順。config.json に書いた値が優先）。
// キーを書いた config.json はリポジトリに入れないこと。ブラウザには送らない（/scene に出すのは「設定済みか」だけ）。
namespace wizengine {
namespace autogen {

struct AiConfig {
    // ---- LLM（OpenAI 互換）----
    std::string llmUrl = "https://api.openai.com/v1";
    std::string llmModel;
    std::string llmKey;
    // 負 = 送らない（推論系のモデルは temperature を 1 以外にすると 400 を返す
    // ため、既定は送らない）。
    double llmTemperature = -1.0;
    int llmTimeoutSec = 300;  // 推論系は 1 回の応答に数分かかる
    // XML が壊れていた・警告が出たときに LLM へ直させる回数（往復の上限）。
    int llmRepairs = 2;
    // 編集 / 追加モードで LLM に見せる今のシーン XML の上限（バイト）。超えたら
    // 「大きすぎる」と断る（途中で切った XML を渡すと、壊れた文書が返ってくる）。
    std::size_t llmMaxSceneBytes = 96 * 1024;

    // ---- 見た目の確認（vision）----
    // 適用したシーンを低解像度で何枚か撮り（エディタカメラ・正面・横・上）、画像付きで
    // LLM に「依頼どおりに見えるか」を聞いて直させる往復の回数。0 = しない。
    // 画像を受けないモデルなら 1 回目で断られ、その時点で止める（シーンは適用済みのまま）。
    int visionRounds = 1;
    int visionWidth = 512;           // 1 枚の大きさ（画素。高さは 16:9 で決まる）
    std::string visionDetail = "low";  // OpenAI の image_url.detail（low / high / auto）
    int visionQuality = 70;          // JPEG の品質（1..100）

    // ---- これまでの流れ（SceneHistory.h）----
    // LLM に渡す履歴の件数（AI の依頼と結果・その間にユーザーが手で変えた所）。
    // 0 = 渡さない（記録はする）。
    int historyEntries = 10;

    // ---- 共通 ----
    std::string caFile;              // 空 = OS / OpenSSL の既定
    // 実行時ファイルのルート（core/AssetError.h の kAssetRoot。テストが
    // 一時フォルダへ向ける）。
    std::string assetRoot = "assets";
    // AI の記録の置き場（assets/ 相対。履歴・LLM との往復・見直しの画像）。
    std::string generatedDir = "generated";

    bool llmConfigured() const { return !llmUrl.empty() && !llmModel.empty(); }
};

// config.json に API キーが無いとき、環境変数から補う（上の順）。
void fillAiKeysFromEnvironment(AiConfig& cfg);

}  // namespace autogen
}  // namespace wizengine
