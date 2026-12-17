#include "formula/FormulaText.h"

namespace wizengine {
namespace formula {

// 標準ライブラリ。書式は FormulaText.h の def（数式のテキスト）で、どの計算式からも
// 呼べる。展開してから普通のノードになるので、C++ と LuaJIT の結果が一致するのは
// 組み込みの語彙と同じ。名前を変える・引数を足すときは既存のシーンの式が読めなく
// ならないように（足すのはよい、変えるのは避ける）。
const std::string& formulaLibraryText() {
    static const std::string text = R"FML(
# ---- 角度 ------------------------------------------------------------------
def wrap(a) = atan2(sin(a), cos(a))       # -pi..pi に折り返す
)FML";
    return text;
}

}  // namespace formula
}  // namespace wizengine
