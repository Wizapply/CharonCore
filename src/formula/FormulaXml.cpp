#include "formula/FormulaXml.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

#include "formula/FormulaText.h"

namespace wizengine {
namespace formula {

namespace {

// 係数の数を読み戻すと同じ double になる最短の書き方で。以前は xml::setNumbers の
// 既定の 10 桁で書いていて、保存して読み直すたびに係数が丸まった（pi が
// 3.141592654 になる、など）。
std::string exactNumbers(const std::vector<double>& v) {
    std::string out;
    char buf[40];
    for (std::size_t i = 0; i < v.size(); ++i) {
        const double x = v[i];
        for (int prec = 10; prec <= 17; ++prec) {
            std::snprintf(buf, sizeof(buf), "%.*g", prec, x);
            if (!std::isfinite(x) || std::strtod(buf, nullptr) == x) break;
        }
        if (i) out += ' ';
        out += std::strcmp(buf, "-0") == 0 ? "0" : buf;
    }
    return out;
}

}  // namespace

xml::Element formulaElement(const FormulaGraphDesc& g) {
    xml::Element f("formula");
    f.set("name", g.name);
    // グローバル（ライブラリ）の計算式は参照だけ（中身はファイルが持つ）。
    if (!g.file.empty()) {
        f.set("file", g.file);
        return f;
    }
    // 数式のテキストで書いた式はテキストが正: 1 行ずつ <source line/> で書き、
    // ノードとワイヤーは書かない（読み込みがテキストから起こし直す = 書いた式と
    // 実行するグラフが食い違わない。LLM や人が <source> を直せばそのまま効く）。
    if (!g.source.empty()) {
        std::size_t b = 0;
        std::string text = g.source;
        if (text.back() != '\n') text += '\n';
        while (b < text.size()) {
            const std::size_t e = text.find('\n', b);
            xml::Element line("source");
            line.set("line", text.substr(b, e - b));
            f.append(std::move(line));
            b = e + 1;
        }
        return f;
    }
    for (const FormulaNodeDesc& n : g.nodes) {
        xml::Element e("node");
        e.setInt("id", n.id);
        e.set("type", n.kind);
        if (!n.name.empty()) e.set("name", n.name);
        if (!n.label.empty()) e.set("label", n.label);
        if (!n.note.empty()) e.set("note", n.note);
        if (!n.params.empty()) e.set("params", exactNumbers(n.params));
        const double pos[2] = {n.x, n.y};
        e.setNumbers("pos", pos, 2);
        f.append(std::move(e));
    }
    for (const FormulaWireDesc& w : g.wires) {
        xml::Element e("wire");
        e.setInt("from", w.from);
        if (w.fromPort != 0) e.setInt("fromPort", w.fromPort);
        e.setInt("to", w.to);
        if (w.port != 0) e.setInt("port", w.port);
        f.append(std::move(e));
    }
    return f;
}

FormulaGraphDesc formulaFromXml(const xml::Element& e,
                                std::vector<std::string>* warnings) {
    xml::Warn warn(warnings);
    return formulaFromXml(e, warn);
}

FormulaGraphDesc formulaFromXml(const xml::Element& e, xml::Warn& warn) {
    FormulaGraphDesc g;
    g.name = e.attr("name");
    const std::string label = "<formula name=\"" + g.name + "\">";
    if (g.name.empty()) warn(label + ": needs a name");
    // 参照（グローバルの計算式）。中身はファイルから入れるので、ここに書いた
    // ノードは読まない。パスの検査は呼び手（文書 / Scene）が行う。
    if (e.has("file")) {
        g.file = e.attr("file");
        if (!e.children().empty()) {
            warn(label + ": file=\"" + g.file + "\" - the <node> / <wire> written here "
                 "are ignored (the file holds them)");
        }
        return g;
    }

    std::set<int> ids;
    int nextId = 1;
    for (const auto& c : e.children()) {
        if (c.name() == "node") {
            FormulaNodeDesc n;
            n.kind = c.attr("type");
            n.name = c.attr("name");
            n.label = c.attr("label");
            n.note = c.attr("note");
            if (!formulaKind(n.kind)) {
                warn(label + ": node type \"" + n.kind + "\" is unknown - ignored");
                continue;
            }
            n.id = c.integer("id", 0);
            if (n.id <= 0 || ids.count(n.id)) {
                // id 省略 / 重複は空き番号を採番（イベントノードと同じ流儀）。
                while (ids.count(nextId)) ++nextId;
                if (n.id > 0) {
                    warn(label + ": node id " + std::to_string(n.id) +
                         " is used twice - renumbered to " + std::to_string(nextId));
                }
                n.id = nextId;
            }
            ids.insert(n.id);
            if (n.id >= nextId) nextId = n.id + 1;
            double p[64];
            std::size_t count = c.numbers("params", p, 64);
            if (count == 0 && c.has("value")) {
                p[0] = c.number("value", 0.0);
                count = 1;
            }
            n.params.assign(p, p + count);
            double pos[2] = {0.0, 0.0};
            c.numbers("pos", pos, 2);
            n.x = pos[0];
            n.y = pos[1];
            g.nodes.push_back(std::move(n));
        } else if (c.name() == "source") {
            // 元のテキスト 1 行ぶん（XML はテキストノードを持たないので属性で）。
            g.source += c.attr("line") + "\n";
        } else if (c.name() == "wire") {
            FormulaWireDesc w;
            w.from = c.integer("from", 0);
            w.fromPort = c.integer("fromPort", 0);
            w.to = c.integer("to", 0);
            w.port = c.integer("port", 0);
            if (w.from <= 0 || w.to <= 0) {
                warn(label + ": <wire> needs from and to - ignored");
                continue;
            }
            g.wires.push_back(w);
        } else {
            warn(label + ": unsupported <" + c.name() + "> - ignored");
        }
    }
    // <source> があれば**テキストが正**: ここでグラフに起こす（<node> / <wire> は
    // 派生物）。古い文書はテキストとノードを両方持っているが、ノードはテキストから
    // 起こしたもの（ノードを直すとテキストは捨てる約束）なので、テキストから起こし
    // 直したものと同じ計算になる（ノードの係数は 10 桁に丸めて保存されていたので、
    // その丸めの差だけ違う）。テキストが起こせない古い文書だけノードを使う。
    if (!g.source.empty()) {
        const bool hadNodes = !g.nodes.empty();
        FormulaGraphDesc built;
        std::string error;
        std::vector<std::string> textWarnings;
        if (formulaFromText(g.source, g.name, built, error, &textWarnings)) {
            built.name = g.name;
            built.source = g.source;
            g = std::move(built);
            for (const auto& w : textWarnings) warn(label + ": " + w);
        } else if (hadNodes) {
            warn(label + ": the <source> text does not compile (" + error +
                 ") - using the stored <node> / <wire> instead");
            g.source.clear();
        } else {
            warn(label + ": the <source> text does not compile (" + error +
                 ") - the formula is empty");
        }
    }
    return g;
}

}  // namespace formula
}  // namespace wizengine
