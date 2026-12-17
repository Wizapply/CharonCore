#include "control/FormulaTools.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <sstream>
#include <vector>

#include "control/ControlSpec.h"
#include "core/FileBytes.h"
#include "core/Json.h"
#include "formula/Formula.h"
#include "formula/FormulaText.h"

namespace wizengine {
namespace control {

namespace fml = wizengine::formula;

namespace {

constexpr std::size_t kMaxText = 1024 * 1024;     // 数式のテキストの上限（XML の適用と同じ）
constexpr long kMaxSteps = 100000;
constexpr long kMaxCells = 2000000;              // steps × 出力の数の上限（応答の大きさ）

// "line 3, col 12 (in f, called from line 9): …" を {line, col, message} に。
nlohmann::json diagnostic(const std::string& text) {
    nlohmann::json d;
    int line = 0, col = 0;
    if (text.rfind("line ", 0) == 0) {
        line = std::atoi(text.c_str() + 5);
        const std::size_t c = text.find(", col ");
        const std::size_t colon = text.find(':');
        if (c != std::string::npos && (colon == std::string::npos || c < colon)) {
            col = std::atoi(text.c_str() + c + 6);
        }
    }
    d["line"] = line;
    d["col"] = col;
    d["message"] = text;
    return d;
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    std::istringstream in(s);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty()) out.push_back(line);
    }
    return out;
}

void ioNames(const fml::FormulaGraphDesc& g, std::vector<std::string>& ins,
             std::vector<std::string>& outs) {
    for (const auto& n : g.nodes) {
        if (n.kind != "in" && n.kind != "out") continue;
        auto& l = n.kind == "in" ? ins : outs;
        if (std::find(l.begin(), l.end(), n.name) == l.end()) l.push_back(n.name);
    }
}

}  // namespace

std::string formulaCheckJson(const std::string& text) {
    nlohmann::json j;
    j["errors"] = nlohmann::json::array();
    j["warnings"] = nlohmann::json::array();
    if (text.size() > kMaxText) {
        j["ok"] = false;
        j["errors"].push_back(diagnostic("the text is larger than 1 MB"));
        return jsonDumpLenient(j);
    }
    fml::FormulaGraphDesc g;
    std::string error;
    std::vector<std::string> warnings;
    const bool ok = fml::formulaFromText(text, "check", g, error, &warnings);
    j["ok"] = ok;
    if (!ok) {
        for (const auto& e : splitLines(error)) j["errors"].push_back(diagnostic(e));
    }
    for (const auto& w : warnings) j["warnings"].push_back(diagnostic(w));
    std::vector<std::string> ins, outs;
    ioNames(g, ins, outs);
    j["inputs"] = ins;
    j["outputs"] = outs;
    j["nodes"] = g.nodes.size();
    j["calls"] = g.groups.size();
    return jsonDumpLenient(j);
}

std::string formulaRunJson(const std::string& body) {
    nlohmann::json out;
    out["ok"] = false;
    out["warnings"] = nlohmann::json::array();
    const nlohmann::json req = nlohmann::json::parse(body, nullptr, false);
    if (req.is_discarded() || !req.is_object()) {
        out["error"] = "the body must be JSON: {text, dt, steps, inputs}";
        return jsonDumpLenient(out);
    }
    const std::string text = jsonString(req, "text", "");
    if (text.size() > kMaxText) {
        out["error"] = "the text is larger than 1 MB";
        return jsonDumpLenient(out);
    }
    double dt = jsonNumber(req, "dt", 0.01);
    if (!std::isfinite(dt) || dt <= 0.0) dt = 0.01;
    dt = std::min(std::max(dt, 1e-6), 10.0);
    long steps = jsonInt(req, "steps", 100);
    steps = std::min(std::max(steps, 1L), kMaxSteps);

    fml::FormulaGraphDesc g;
    std::string error;
    std::vector<std::string> warnings;
    if (!fml::formulaFromText(text, "run", g, error, &warnings)) {
        out["error"] = error;
        out["errors"] = nlohmann::json::array();
        for (const auto& e : splitLines(error)) out["errors"].push_back(diagnostic(e));
        return jsonDumpLenient(out);
    }
    for (const auto& w : warnings) out["warnings"].push_back(diagnostic(w));
    std::vector<std::string> ins, outs;
    ioNames(g, ins, outs);
    if (outs.empty()) {
        out["error"] = "the formula has no outputs";
        return jsonDumpLenient(out);
    }
    if (steps * long(outs.size()) > kMaxCells) steps = std::max(1L, kMaxCells / long(outs.size()));
    std::vector<std::string> errors, cwarn;
    auto program = fml::FormulaProgram::compile(g, ins, outs, errors, cwarn);
    if (!program) {
        out["error"] = errors.empty() ? std::string("the formula cannot be compiled") : errors.front();
        return jsonDumpLenient(out);
    }
    // 入力: 数（一定）か値の列（足りなければ最後の値）。知らない名前は警告。
    const nlohmann::json inputs = req.contains("inputs") ? req["inputs"] : nlohmann::json::object();
    std::vector<std::vector<double>> series(ins.size());
    if (inputs.is_object()) {
        for (auto it = inputs.begin(); it != inputs.end(); ++it) {
            const auto pos = std::find(ins.begin(), ins.end(), it.key());
            if (pos == ins.end()) {
                out["warnings"].push_back(diagnostic("input \"" + it.key() + "\" is not read by the formula"));
                continue;
            }
            std::vector<double>& s = series[std::size_t(pos - ins.begin())];
            if (it.value().is_number()) {
                s.push_back(it.value().get<double>());
            } else if (it.value().is_array()) {
                for (const auto& v : it.value()) {
                    s.push_back(v.is_number() ? v.get<double>() : 0.0);
                    if (long(s.size()) >= steps) break;
                }
            }
        }
    }
    auto inst = program->interpret();
    std::vector<double> in(ins.size() + 1, 0.0), o(outs.size() + 1, 0.0);
    std::vector<std::vector<double>> results(outs.size());
    nlohmann::json time = nlohmann::json::array();
    for (long k = 0; k < steps; ++k) {
        for (std::size_t i = 0; i < ins.size(); ++i) {
            const auto& s = series[i];
            in[i] = s.empty() ? 0.0 : s[std::min<std::size_t>(std::size_t(k), s.size() - 1)];
        }
        inst->eval(in.data(), o.data(), dt);
        time.push_back(double(k) * dt);
        for (std::size_t j = 0; j < outs.size(); ++j) results[j].push_back(o[j]);
    }
    out["ok"] = true;
    out["time"] = std::move(time);
    nlohmann::json res = nlohmann::json::object();
    for (std::size_t j = 0; j < outs.size(); ++j) {
        nlohmann::json col = nlohmann::json::array();
        for (double v : results[j]) {
            if (std::isfinite(v)) col.push_back(v);
            else col.push_back(nullptr);  // NaN / inf は JSON に書けないので null
        }
        res[outs[j]] = std::move(col);
    }
    out["outputs"] = std::move(res);
    out["inputs"] = ins;
    return jsonDumpLenient(out);
}

std::string formulaSpecMarkdown() {
    return fml::formulaSpecText() + controlSignalSpecText();
}

std::string formulaLibraryListJson() {
    nlohmann::json j;
    j["files"] = nlohmann::json::array();
    std::vector<std::string> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("assets/formulas/lib", ec), end; !ec && it != end;
         it.increment(ec)) {
        const auto& p = it->path();
        if (p.extension() == ".fml") names.push_back("lib/" + p.stem().string());
    }
    std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
        if (a == "lib/std" || b == "lib/std") return a == "lib/std" && b != "lib/std";  // 先頭に
        return a < b;
    });
    for (const auto& n : names) {
        nlohmann::json e;
        e["name"] = n;
        std::string text, reason, error;
        int functions = 0;
        if (!fml::formulaReadLibraryFile(n, text, reason)) {
            e["error"] = reason;
        } else if (!fml::formulaCheckLibraryText(n, text, error, &functions)) {
            e["error"] = error;
        }
        e["functions"] = functions;
        j["files"].push_back(std::move(e));
    }
    j["status"] = fml::formulaLibraryStatus();
    return jsonDumpLenient(j);
}

std::string formulaLibraryRead(const std::string& name) {
    std::string text, reason;
    if (!fml::formulaLibraryNameOk(name) || !fml::formulaReadLibraryFile(name, text, reason)) return "";
    return text;
}

std::string formulaLibraryCheckJson(const std::string& name, const std::string& text) {
    nlohmann::json j;
    std::string error;
    int functions = 0;
    j["ok"] = fml::formulaCheckLibraryText(name, text, error, &functions);
    if (!error.empty()) {
        j["error"] = error;
        j["errors"] = nlohmann::json::array({diagnostic(error)});
    }
    j["functions"] = functions;
    return jsonDumpLenient(j);
}

std::string formulaLibraryWriteJson(const std::string& name, const std::string& text) {
    nlohmann::json j;
    j["ok"] = false;
    std::string error;
    int functions = 0;
    if (text.size() > kMaxText) {
        j["error"] = "the text is larger than 1 MB";
        return jsonDumpLenient(j);
    }
    // 読めないテキストは書かない（書くと、壊れたファイルを前の中身で読み続けることになる）。
    if (!fml::formulaCheckLibraryText(name, text, error, &functions)) {
        j["error"] = error;
        return jsonDumpLenient(j);
    }
    const std::string path = fml::formulaLibraryPath(name);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::string reason;
    if (!writeFileBytes(utf8Path(path), std::vector<std::uint8_t>(text.begin(), text.end()), reason)) {
        j["error"] = "cannot write " + path + " (" + reason + ")";
        return jsonDumpLenient(j);
    }
    j["ok"] = true;
    j["functions"] = functions;
    j["path"] = path;
    return jsonDumpLenient(j);
}

}  // namespace control
}  // namespace wizengine
