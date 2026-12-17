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

// 関数ファイル（assets/formulas/lib/*.fml = 標準ライブラリ lib/std と use の関数ファイル）を
// 実行中に読む・直す口。書いたファイルはエンジンが 1 秒以内に気づき、テキストの計算式を
// 起こし直す（ControlComponent::watchFormulaFiles）。
//   一覧 → {files:[{name, functions, error?}], status}
std::string formulaLibraryListJson();
//   中身（テキスト。無ければ空）
std::string formulaLibraryRead(const std::string& name);
//   書く前の検査 → {ok, error?, functions}
std::string formulaLibraryCheckJson(const std::string& name, const std::string& text);
//   書く（読めないテキストは書かない）→ {ok, error?, functions, path}
std::string formulaLibraryWriteJson(const std::string& name, const std::string& text);

}  // namespace control
}  // namespace wizengine
