#pragma once

#include <string>

// 計算式の検査と試し回し（保存しない・シーンを使わない）。HTTP の
// POST <prefix>/formula/check・/formula/run と GET /formula/spec の中身（main がつなぐ）。
// 数式を直す人・LLM が「書く → 確かめる → 直す」を回すための口。
namespace wizengine {
namespace control {

// 本文 = 数式のテキスト。→ {ok, errors:[{line, col, message}], warnings:[{line, col, message}],
// inputs, outputs, nodes, calls}
std::string formulaCheckJson(const std::string& text);

// 本文 = JSON {text, dt (s、既定 0.01), steps (既定 100), inputs:{名前: 数 | [値の列]}}。
// → {ok, error?, warnings, time:[...], outputs:{名前:[...]}}。C++ のインタプリタで回す。
// 入力の列が steps より短ければ最後の値を保つ、渡さない入力は 0。
std::string formulaRunJson(const std::string& body);

// 書き方の仕様（Markdown）= formula::formulaSpecText + 信号の一覧。
std::string formulaSpecMarkdown();

}  // namespace control
}  // namespace wizengine
