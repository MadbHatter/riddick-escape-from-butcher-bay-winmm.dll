#include "shader.h"

#include <cstring>
#include <vector>

namespace rf {

namespace {

const char* const kArbOps[] = {"ABS", "ADD", "CMP", "COS", "DP3", "DP4", "DPH", "DST", "EX2", "FLR", "FRC", "KIL",
                               "LG2", "LIT", "LRP", "MAD", "MAX", "MIN", "MOV", "MUL", "POW", "RCP", "RSQ", "SCS",
                               "SGE", "SIN", "SLT", "SUB", "SWZ", "TEX", "TXB", "TXP", "XPD"};

bool IsArbOp(const std::string& op) {
    for (const char* o : kArbOps)
        if (op == o) return true;
    return false;
}

std::string Trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool StartsWithWord(const std::string& s, const char* word) {
    size_t n = strlen(word);
    return s.compare(0, n, word) == 0 && (s.size() == n || s[n] == ' ' || s[n] == '\t');
}

void ReplaceAll(std::string& s, const std::string& from, const std::string& to) {
    for (size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size()) s.replace(pos, from.size(), to);
}

// Split operands on top-level commas ({...} inline constants contain commas).
std::vector<std::string> SplitOperands(const std::string& s) {
    std::vector<std::string> out;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') ++depth;
        else if (s[i] == '}') --depth;
        else if (s[i] == ',' && depth == 0) {
            out.push_back(Trim(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    out.push_back(Trim(s.substr(start)));
    return out;
}

struct Lowering {
    std::vector<std::string> out;
    int maxTemps = 0;
    std::string error;

    std::string Temp(int& used) {
        std::string t = "rf_t" + std::to_string(used++);
        if (used > maxTemps) maxTemps = used;
        return t;
    }

    // |x| and -|x| source modifiers -> ABS into a temp.
    bool LowerAbs(std::string& operand, int& used) {
        size_t bar = operand.find('|');
        if (bar == std::string::npos) return true;
        size_t end = operand.rfind('|');
        if (end == bar) {
            error = "unbalanced |" + operand;
            return false;
        }
        std::string prefix = Trim(operand.substr(0, bar));
        if (!prefix.empty() && prefix != "-") {
            error = "unsupported abs operand " + operand;
            return false;
        }
        std::string inner = Trim(operand.substr(bar + 1, end - bar - 1));
        std::string suffix = Trim(operand.substr(end + 1));
        std::string t = Temp(used);
        out.push_back("ABS " + t + ", " + inner);
        operand = prefix + t + suffix;
        return true;
    }

    bool Instruction(const std::string& stmt) {
        size_t sp = stmt.find_first_of(" \t");
        std::string op = stmt.substr(0, sp);
        std::string args = sp == std::string::npos ? std::string() : Trim(stmt.substr(sp));

        std::string sat;
        if (op.size() > 4 && op.compare(op.size() - 4, 4, "_SAT") == 0) {
            sat = "_SAT";
            op.resize(op.size() - 4);
        }
        std::string base = op;
        if (!IsArbOp(op) && op.size() > 3) {
            char prec = op.back();
            if (prec == 'R' || prec == 'H' || prec == 'X') base = op.substr(0, op.size() - 1);
        }
        if (args.find('(') != std::string::npos) {
            error = "condition codes not supported: " + stmt;
            return false;
        }

        std::vector<std::string> ops = SplitOperands(args);
        int used = 0;
        for (size_t i = 1; i < ops.size(); ++i)
            if (!LowerAbs(ops[i], used)) return false;

        if (IsArbOp(base)) {
            std::string s = base + sat + " " + ops[0];
            for (size_t i = 1; i < ops.size(); ++i) s += ", " + ops[i];
            out.push_back(s);
            return true;
        }
        if (base == "NRM" && ops.size() == 2) {
            std::string t = Temp(used);
            out.push_back("DP3 " + t + ".w, " + ops[1] + ", " + ops[1]);
            out.push_back("RSQ " + t + ".w, " + t + ".w");
            out.push_back("MUL" + sat + " " + ops[0] + ", " + ops[1] + ", " + t + ".w");
            return true;
        }
        if (base == "DIV" && ops.size() == 3) {
            std::string t = Temp(used);
            out.push_back("RCP " + t + ".w, " + ops[2]);
            out.push_back("MUL" + sat + " " + ops[0] + ", " + ops[1] + ", " + t + ".w");
            return true;
        }
        error = "unsupported instruction: " + stmt;
        return false;
    }
};

}  // namespace

bool PatchFragmentProgram(const std::string& src, const ShaderPatchOptions& opt, std::string& out, std::string& error) {
    out.clear();
    error.clear();
    if (src.compare(0, 10, "!!ARBfp1.0") != 0) return false;

    const bool isNV = src.find("OPTION NV_fragment_program") != std::string::npos;
    const bool isFP2 = src.find("OPTION NV_fragment_program2") != std::string::npos;

    std::string text = src;
    bool changed = false;
    if (opt.depthUnit >= 0 && isFP2 && text.find("texture[6]") != std::string::npos) {
        ReplaceAll(text, "texture[6]", "texture[" + std::to_string(opt.depthUnit) + "]");
        changed = true;
    }
    if (!(opt.translateNV && isNV)) {
        if (changed) out = text;
        return changed;
    }

    // Drop comments, then work statement by statement (statements may span lines).
    std::string code;
    code.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '#') {
            while (i < text.size() && text[i] != '\n') ++i;
        }
        if (i < text.size()) code += text[i];
    }
    code = code.substr(10);  // "!!ARBfp1.0"

    Lowering low;
    std::vector<std::string> options;
    size_t start = 0;
    bool sawEnd = false;
    while (start < code.size()) {
        size_t semi = code.find(';', start);
        std::string stmt = Trim(code.substr(start, semi == std::string::npos ? std::string::npos : semi - start));
        start = semi == std::string::npos ? code.size() : semi + 1;
        if (stmt.empty()) continue;
        if (semi == std::string::npos) {
            if (stmt != "END") {
                error = "trailing text: " + stmt;
                return false;
            }
            sawEnd = true;
            break;
        }
        if (StartsWithWord(stmt, "OPTION")) {
            if (stmt.find("NV_fragment_program") == std::string::npos) options.push_back(stmt);
            continue;
        }
        if (StartsWithWord(stmt, "SHORT") || StartsWithWord(stmt, "LONG")) stmt = Trim(stmt.substr(stmt.find_first_of(" \t")));
        if (StartsWithWord(stmt, "TEMP") || StartsWithWord(stmt, "PARAM") || StartsWithWord(stmt, "ATTRIB") ||
            StartsWithWord(stmt, "OUTPUT") || StartsWithWord(stmt, "ALIAS")) {
            low.out.push_back(stmt);
            continue;
        }
        if (!low.Instruction(stmt)) {
            error = low.error;
            return false;
        }
    }
    if (!sawEnd) {
        error = "missing END";
        return false;
    }

    out = "!!ARBfp1.0\n";
    for (const std::string& o : options) out += o + ";\n";
    if (low.maxTemps) {
        out += "TEMP";
        for (int i = 0; i < low.maxTemps; ++i) out += (i ? ", rf_t" : " rf_t") + std::to_string(i);
        out += ";\n";
    }
    for (const std::string& s : low.out) out += s + ";\n";
    out += "END\n";
    return true;
}

}  // namespace rf
