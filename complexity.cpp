// Static time-complexity estimator for C/C++ source files.
//
//   Build: g++ -std=c++17 -O2 complexity.cpp -o complexity
//   Usage: ./complexity <source-file> <function-name>
//
// A lightweight lexer/parser turns the function (and anything it calls in the
// same file) into a small tree, extracts the "tracked variable" facts for each
// loop (start value, bound, +/-, *//, exponent) and recursive call (+/- and *//
// on the argument), then runs the traversal from the pseudocode.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// ======================= Complexity =======================
// n^poly * (log n)^logp, or expBase^n (times those) when expBase > 0.
struct Complexity {
    double poly = 0;
    double logp = 0;
    int expBase = 0;

    static Complexity O1() { return {}; }
    static Complexity N() { return {1, 0, 0}; }
    static Complexity LogN() { return {0, 1, 0}; }

    bool operator<(const Complexity& o) const {
        if (expBase != o.expBase) return expBase < o.expBase;
        if (poly != o.poly) return poly < o.poly;
        return logp < o.logp;
    }
    bool operator>(const Complexity& o) const { return o < *this; }
    Complexity operator*(const Complexity& o) const {
        return {poly + o.poly, logp + o.logp, std::max(expBase, o.expBase)};
    }

    std::string str() const {
        std::vector<std::string> parts;
        auto pw = [](const std::string& base, double p) {
            std::ostringstream s;
            s << base;
            if (p != 1) s << "^" << p;
            return s.str();
        };
        if (expBase > 0) parts.push_back(std::to_string(expBase) + "^n");
        if (poly > 0) parts.push_back(pw("n", poly));
        if (logp > 0) parts.push_back(pw("log n", logp));
        if (parts.empty()) return "O(1)";
        std::string out = "O(";
        for (size_t i = 0; i < parts.size(); ++i) out += (i ? " * " : "") + parts[i];
        return out + ")";
    }
};

// ======================= Program model =======================
struct LoopInfo {
    double sval = 0;               // n1 start value
    bool condDependsOnN = true;    // n2 is the bound / start a function of the input?
    double add = 1;                // n3 +/- on tracked variable
    double mult = 0;               // n4 * or / on tracked variable
    double exp = 0;                // n5 exponent on tracked variable
    bool sqrtBound = false;        // condition looks like i*i <= n
};

struct FuncInfo {
    double addrec = 0;             // n6 +/- inside recursive call
    double multrec = 0;            // n7 * or / inside recursive call
};

struct Stmt {
    enum Kind { Block, Branch, Loop, Function, Call, Decl } kind = Block;
    std::string name;
    std::vector<Stmt> body;
    LoopInfo loop;
    FuncInfo fn;
    int line = 0;
    bool returns = false;          // statement always leaves the function
    bool guardReturn = false;      // `if (c) return ...;` with no else
};

struct Program {
    std::map<std::string, const Stmt*> functions;
    std::vector<std::unique_ptr<Stmt>> owned;
};

static std::vector<std::string> g_warnings;
static void warn(const std::string& s) {
    if (std::find(g_warnings.begin(), g_warnings.end(), s) == g_warnings.end())
        g_warnings.push_back(s);
}

// ======================= Traversal =======================
struct Context {
    const Program* prog;
    std::set<std::string> visited;
    std::vector<std::string> callStack;
    std::map<std::string, int> numrec;          // n8
    std::map<std::string, Complexity> memo;
};

static bool onStack(const Context& c, const std::string& f) {
    return std::find(c.callStack.begin(), c.callStack.end(), f) != c.callStack.end();
}

static bool builtinCost(const std::string& n, Complexity& out) {
    static const std::set<std::string> nlogn = {"sort", "stable_sort", "partial_sort"};
    static const std::set<std::string> lin = {"accumulate", "reverse", "max_element", "min_element",
        "fill", "copy", "for_each", "find_if", "count_if", "unique", "iota", "memset", "memcpy",
        "strlen", "strcmp"};
    static const std::set<std::string> lg = {"binary_search", "lower_bound", "upper_bound"};
    if (nlogn.count(n)) { out = {1, 1, 0}; return true; }
    if (lin.count(n))   { out = Complexity::N(); return true; }
    if (lg.count(n))    { out = Complexity::LogN(); return true; }
    return false;
}

Complexity traverse(const Stmt& stmt, Context& ctx) {
    Complexity largest_nested_tc = Complexity::O1();
    Complexity tc = Complexity::O1();

    if (stmt.kind == Stmt::Decl) return tc;

    if (stmt.kind == Stmt::Call) {
        auto it = ctx.prog->functions.find(stmt.name);
        if (it == ctx.prog->functions.end()) {
            Complexity b;
            return builtinCost(stmt.name, b) ? b : tc;
        }
        if (onStack(ctx, stmt.name)) {                 // isRecursive
            ctx.numrec[stmt.name] += 1;
            return tc;
        }
        if (auto m = ctx.memo.find(stmt.name); m != ctx.memo.end()) return m->second;
        return traverse(*it->second, ctx);
    }

    // Exclusive alternatives (if/else): recursion count is the max, not the sum.
    if (stmt.kind == Stmt::Branch) {
        auto before = ctx.numrec;
        auto merged = before;
        for (const Stmt& child : stmt.body) {
            ctx.numrec = before;
            Complexity nested_tc = traverse(child, ctx);
            if (nested_tc > largest_nested_tc) largest_nested_tc = nested_tc;
            for (auto& [k, v] : ctx.numrec) merged[k] = std::max(merged[k], v);
        }
        ctx.numrec = merged;
        return largest_nested_tc;
    }

    if (stmt.kind == Stmt::Function) {
        ctx.visited.insert(stmt.name);
        ctx.callStack.push_back(stmt.name);
        ctx.numrec[stmt.name] = 0;
    }

    for (const Stmt& child : stmt.body) {
        Complexity nested_tc = traverse(child, ctx);
        if (nested_tc > largest_nested_tc) largest_nested_tc = nested_tc;
    }
    tc = largest_nested_tc;

    if (stmt.kind == Stmt::Function) {
        int numrec = ctx.numrec[stmt.name];
        const FuncInfo& f = stmt.fn;
        if (numrec >= 1 && f.addrec == 0 && f.multrec == 0)
            warn("function '" + stmt.name + "': couldn't tell how the argument shrinks in the "
                 "recursive call (expected n-c or n/c); assuming worst case");
        if (numrec == 1) {
            Complexity depth = (f.multrec != 0) ? Complexity::LogN() : Complexity::N();
            tc = depth * largest_nested_tc;
        } else if (numrec > 1) {
            if (f.addrec != 0) {
                tc = Complexity{0, 0, numrec};                       // numrec^h, h ~ n
            } else if (f.multrec != 0) {                             // n^(log_b numrec)
                double b = f.multrec > 1 ? f.multrec : 2;
                double c = std::log((double)numrec) / std::log(b);
                double w = largest_nested_tc.poly;
                if (w < c)       tc = Complexity{c, 0, 0};
                else if (w == c) tc = Complexity{c, largest_nested_tc.logp + 1, 0};
                else             tc = largest_nested_tc;
            } else {
                tc = Complexity{0, 0, numrec};
            }
        }
        ctx.callStack.pop_back();
        ctx.memo[stmt.name] = tc;
    }

    if (stmt.kind == Stmt::Loop) {
        const LoopInfo& l = stmt.loop;
        Complexity iters;
        if (!l.condDependsOnN)           iters = Complexity::O1();
        else if (l.exp != 0 || l.mult != 0) iters = Complexity::LogN();
        else if (l.sqrtBound)            iters = Complexity{0.5, 0, 0};
        else                             iters = Complexity::N();
        tc = iters * largest_nested_tc;
    }
    return tc;
}

// ======================= Lexer =======================
struct Token {
    enum Kind { Id, Num, Str, Op } kind;
    std::string text;
    int line;
};

static std::vector<Token> lex(const std::string& s) {
    std::vector<Token> out;
    size_t i = 0, n = s.size();
    int line = 1;
    bool lineStart = true;
    static const char* ops3[] = {"<<=", ">>=", "..."};
    static const char* ops2[] = {"<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "++", "--", "+=",
                                 "-=", "*=", "/=", "%=", "&=", "|=", "^=", "->", "::"};
    while (i < n) {
        char c = s[i];
        if (c == '\n') { ++line; lineStart = true; ++i; continue; }
        if (std::isspace((unsigned char)c)) { ++i; continue; }
        if (c == '#' && lineStart) {
            while (i < n && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') { ++line; ++i; }
                ++i;
            }
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') { while (i < n && s[i] != '\n') ++i; continue; }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) { if (s[i] == '\n') ++line; ++i; }
            i += 2;
            continue;
        }
        lineStart = false;
        if (c == '"' || c == '\'') {
            char q = c; ++i;
            while (i < n && s[i] != q) { if (s[i] == '\\') ++i; if (i < n && s[i] == '\n') ++line; ++i; }
            ++i;
            out.push_back({Token::Str, "\"\"", line});
            continue;
        }
        if (std::isdigit((unsigned char)c) || (c == '.' && i + 1 < n && std::isdigit((unsigned char)s[i + 1]))) {
            size_t b = i;
            while (i < n && (std::isalnum((unsigned char)s[i]) || s[i] == '.')) ++i;
            out.push_back({Token::Num, s.substr(b, i - b), line});
            continue;
        }
        if (std::isalpha((unsigned char)c) || c == '_') {
            size_t b = i;
            while (i < n && (std::isalnum((unsigned char)s[i]) || s[i] == '_')) ++i;
            out.push_back({Token::Id, s.substr(b, i - b), line});
            continue;
        }
        bool matched = false;
        for (const char* o : ops3) if (s.compare(i, 3, o) == 0) { out.push_back({Token::Op, o, line}); i += 3; matched = true; break; }
        if (matched) continue;
        for (const char* o : ops2) if (s.compare(i, 2, o) == 0) { out.push_back({Token::Op, o, line}); i += 2; matched = true; break; }
        if (matched) continue;
        out.push_back({Token::Op, std::string(1, c), line});
        ++i;
    }
    return out;
}

using Toks = std::vector<Token>;
struct Range { size_t b, e; };
static const size_t NPOS = (size_t)-1;

static bool isOpen(const std::string& s)  { return s == "(" || s == "[" || s == "{"; }
static bool isClose(const std::string& s) { return s == ")" || s == "]" || s == "}"; }

static size_t matchForward(const Toks& t, size_t open) {
    int d = 0;
    for (size_t k = open; k < t.size(); ++k) {
        if (isOpen(t[k].text)) ++d;
        else if (isClose(t[k].text) && --d == 0) return k;
    }
    return t.size() - 1;
}
static size_t matchBackward(const Toks& t, size_t close) {
    int d = 0;
    for (size_t k = close + 1; k-- > 0;) {
        if (isClose(t[k].text)) ++d;
        else if (isOpen(t[k].text) && --d == 0) return k;
    }
    return NPOS;
}

static bool isKeyword(const std::string& s) {
    static const std::set<std::string> k = {"if", "for", "while", "switch", "catch", "return", "sizeof",
        "else", "do", "case", "default", "new", "delete", "throw", "typeid", "alignof", "decltype",
        "static_assert", "int", "long", "short", "char", "float", "double", "bool", "unsigned",
        "signed", "void", "auto", "const", "operator", "defined", "constexpr", "static", "true", "false"};
    return k.count(s) > 0;
}
static double numVal(const Token& x) { return std::strtod(x.text.c_str(), nullptr); }

static std::vector<Range> splitTopLevel(const Toks& t, size_t b, size_t e, const std::string& sep) {
    std::vector<Range> out;
    size_t start = b;
    int d = 0;
    for (size_t k = b; k < e; ++k) {
        if (isOpen(t[k].text)) ++d;
        else if (isClose(t[k].text)) --d;
        else if (d == 0 && t[k].text == sep) { out.push_back({start, k}); start = k + 1; }
    }
    out.push_back({start, e});
    return out;
}

static void collectCalls(const Toks& t, size_t b, size_t e, std::vector<Stmt>& out) {
    for (size_t k = b; k + 1 < e; ++k)
        if (t[k].kind == Token::Id && t[k + 1].text == "(" && !isKeyword(t[k].text)) {
            Stmt c;
            c.kind = Stmt::Call;
            c.name = t[k].text;
            c.line = t[k].line;
            out.push_back(c);
        }
}

// ======================= Fact extraction =======================
using Halved = std::map<std::string, double>;   // var -> divisor, e.g. mid = (lo+hi)/2

static Halved computeHalved(const Toks& t, size_t b, size_t e) {
    Halved h;
    for (size_t k = b; k + 2 < e; ++k) {
        if (t[k].kind != Token::Id) continue;
        const std::string& op = t[k + 1].text;
        if (op == "/=" && t[k + 2].kind == Token::Num && numVal(t[k + 2]) > 1) h[t[k].text] = numVal(t[k + 2]);
        else if (op == ">>=" && t[k + 2].kind == Token::Num) h[t[k].text] = std::pow(2, numVal(t[k + 2]));
        else if (op == "=") {
            for (size_t m = k + 2; m + 1 < e && t[m].text != ";"; ++m) {
                if (t[m].text == "/" && t[m + 1].kind == Token::Num && numVal(t[m + 1]) > 1) { h[t[k].text] = numVal(t[m + 1]); break; }
                if (t[m].text == ">>" && t[m + 1].kind == Token::Num) { h[t[k].text] = std::pow(2, numVal(t[m + 1])); break; }
            }
        }
    }
    return h;
}

// Looks for updates to `v` in [b,e) and records them in li. Returns true if any recognized.
static bool analyzeUpdate(const Toks& t, size_t b, size_t e, const std::string& v,
                          const Halved& halved, LoopInfo& li) {
    bool found = false;
    auto num = [&](size_t k, double d) { return (k < e && t[k].kind == Token::Num) ? numVal(t[k]) : d; };
    for (size_t k = b; k < e; ++k) {
        if (t[k].kind != Token::Id || t[k].text != v) continue;
        std::string nx = k + 1 < e ? t[k + 1].text : "";
        if (nx == "++" || nx == "--" || (k > b && (t[k - 1].text == "++" || t[k - 1].text == "--"))) {
            li.add = 1; found = true;
        } else if (nx == "+=" || nx == "-=") {
            li.add = num(k + 2, 1); found = true;
        } else if (nx == "*=") {
            if (k + 2 < e && t[k + 2].text == v) li.exp = 2; else li.mult = num(k + 2, 2);
            found = true;
        } else if (nx == "/=") {
            li.mult = num(k + 2, 2); found = true;
        } else if (nx == "<<=" || nx == ">>=") {
            li.mult = std::pow(2, num(k + 2, 1)); found = true;
        } else if (nx == "=") {
            size_t end = k + 2;
            while (end < e && t[end].text != ";") ++end;
            bool done = false;
            for (size_t q = k + 2; q + 1 < end && !done; ++q) {
                if (t[q].text == "/" && t[q + 1].kind == Token::Num) { li.mult = numVal(t[q + 1]); done = true; }
                else if (t[q].text == ">>" && t[q + 1].kind == Token::Num) { li.mult = std::pow(2, numVal(t[q + 1])); done = true; }
            }
            if (!done && k + 3 < end && t[k + 2].text == v) {
                const std::string& o = t[k + 3].text;
                if (o == "*") {
                    if (k + 4 < end && t[k + 4].text == v) li.exp = 2; else li.mult = num(k + 4, 2);
                    done = true;
                } else if (o == "+" || o == "-") {
                    li.add = num(k + 4, 1); done = true;
                }
            }
            if (!done)
                for (size_t q = k + 2; q < end && !done; ++q)
                    if (t[q].kind == Token::Id) {
                        auto h = halved.find(t[q].text);
                        if (h != halved.end()) { li.mult = h->second; done = true; }
                    }
            if (done) found = true;
        }
    }
    return found;
}

// Looks at the clause of `cond` that mentions v: sqrt-style bound and whether the bound is a literal.
static void analyzeCond(const Toks& t, Range cond, const std::string& v, LoopInfo& li, bool& boundConst) {
    boundConst = false;
    std::vector<Range> clauses;
    size_t start = cond.b;
    int d = 0;
    for (size_t k = cond.b; k < cond.e; ++k) {
        if (isOpen(t[k].text)) ++d;
        else if (isClose(t[k].text)) --d;
        else if (d == 0 && (t[k].text == "&&" || t[k].text == "||")) { clauses.push_back({start, k}); start = k + 1; }
    }
    clauses.push_back({start, cond.e});
    Range cl = clauses[0];
    for (auto& r : clauses) {
        bool has = false;
        for (size_t k = r.b; k < r.e; ++k) if (t[k].text == v) has = true;
        if (has) { cl = r; break; }
    }
    for (size_t k = cl.b; k + 2 < cl.e; ++k)
        if (t[k].text == v && t[k + 1].text == "*" && t[k + 2].text == v) li.sqrtBound = true;

    static const std::set<std::string> cmp = {"<", "<=", ">", ">=", "!=", "=="};
    size_t ci = NPOS;
    d = 0;
    for (size_t k = cl.b; k < cl.e; ++k) {
        if (isOpen(t[k].text)) ++d;
        else if (isClose(t[k].text)) --d;
        else if (d == 0 && cmp.count(t[k].text)) { ci = k; break; }
    }
    if (ci == NPOS) return;
    auto has = [&](size_t b, size_t e) { for (size_t k = b; k < e; ++k) if (t[k].text == v) return true; return false; };
    Range bound = has(cl.b, ci) ? Range{ci + 1, cl.e} : (has(ci + 1, cl.e) ? Range{cl.b, ci} : Range{ci + 1, cl.e});
    boundConst = bound.b < bound.e;
    for (size_t k = bound.b; k < bound.e; ++k)
        if (t[k].kind == Token::Id || t[k].kind == Token::Str) boundConst = false;
}

static FuncInfo computeRecInfo(const Toks& t, const std::set<std::string>& params, const std::string& name,
                               size_t b, size_t e, const Halved& halved) {
    FuncInfo info;
    for (size_t k = b; k + 1 < e; ++k) {
        if (t[k].kind != Token::Id || t[k].text != name || t[k + 1].text != "(") continue;
        size_t close = matchForward(t, k + 1);
        for (Range a : splitTopLevel(t, k + 2, close, ",")) {
            double div = 0;
            for (size_t q = a.b; q < a.e; ++q) {
                if (t[q].kind == Token::Id) {
                    auto h = halved.find(t[q].text);
                    if (h != halved.end()) div = std::max(div, h->second);
                }
                if (q + 1 < a.e && t[q].text == "/" && t[q + 1].kind == Token::Num) div = std::max(div, numVal(t[q + 1]));
                if (q + 1 < a.e && t[q].text == ">>" && t[q + 1].kind == Token::Num) div = std::max(div, std::pow(2, numVal(t[q + 1])));
            }
            if (div > 1) { info.multrec = std::max(info.multrec, div); continue; }
            for (size_t q = a.b; q < a.e; ++q) {
                if (t[q].kind != Token::Id || !params.count(t[q].text)) continue;
                if (q + 1 < a.e && (t[q + 1].text == "-" || t[q + 1].text == "+"))
                    info.addrec = std::max(info.addrec, (q + 2 < a.e && t[q + 2].kind == Token::Num) ? numVal(t[q + 2]) : 1.0);
                else if (q > a.b && t[q - 1].text == "--")
                    info.addrec = std::max(info.addrec, 1.0);
            }
        }
    }
    return info;
}

// ======================= Statement parser =======================
struct Parser {
    const Toks& t;
    Halved halved;
    size_t p = 0;
    explicit Parser(const Toks& tt) : t(tt) {}

    bool at(const char* s) const { return p < t.size() && t[p].text == s; }
    static Stmt mk(Stmt::Kind k) { Stmt s; s.kind = k; return s; }

    // Turns `if (c) return ...; rest...` into Branch[then, rest] so the two are treated as exclusive.
    static std::vector<Stmt> fold(std::vector<Stmt>& items, size_t start) {
        std::vector<Stmt> out;
        for (size_t i = start; i < items.size(); ++i) {
            out.push_back(items[i]);
            if (items[i].guardReturn) {
                Stmt rest = mk(Stmt::Block);
                rest.body = fold(items, i + 1);
                out.back().body.back().body[1] = std::move(rest);
                break;
            }
        }
        return out;
    }

    Stmt compound() {
        Stmt s = mk(Stmt::Block);
        ++p;  // {
        std::vector<Stmt> items;
        while (p < t.size() && t[p].text != "}") items.push_back(statement());
        ++p;
        s.body = fold(items, 0);
        s.returns = !items.empty() && items.back().returns;
        return s;
    }

    Stmt statement() {
        if (p >= t.size()) return mk(Stmt::Decl);
        const std::string x = t[p].text;
        if (x == "{") return compound();
        if (x == ";") { ++p; return mk(Stmt::Decl); }
        if (x == "for") return forLoop();
        if (x == "while") return whileLoop();
        if (x == "do") return doWhile();
        if (x == "if") return ifStmt();
        if (x == "switch") {
            ++p;
            Stmt s = mk(Stmt::Block);
            if (at("(")) { size_t c = matchForward(t, p); collectCalls(t, p + 1, c, s.body); p = c + 1; }
            s.body.push_back(statement());
            return s;
        }
        if (x == "try") {
            ++p;
            Stmt s = mk(Stmt::Block);
            s.body.push_back(statement());
            while (at("catch")) { ++p; if (at("(")) p = matchForward(t, p) + 1; s.body.push_back(statement()); }
            return s;
        }
        if (x == "case" || x == "default") {
            while (p < t.size() && t[p].text != ":") ++p;
            ++p;
            return mk(Stmt::Decl);
        }
        size_t b = p;
        int depth = 0;
        while (p < t.size()) {
            const std::string& s = t[p].text;
            if (isOpen(s)) ++depth;
            else if (isClose(s)) { if (depth == 0) break; --depth; }
            else if (s == ";" && depth == 0) break;
            ++p;
        }
        size_t e = p;
        if (p < t.size() && t[p].text == ";") ++p;
        if (p == b) ++p;  // guarantee progress
        Stmt s = mk(Stmt::Block);
        collectCalls(t, b, e, s.body);
        if (s.body.empty()) s.kind = Stmt::Decl;
        s.line = t[b].line;
        s.returns = (x == "return" || x == "throw");
        return s;
    }

    Stmt ifStmt() {
        ++p;
        if (at("constexpr")) ++p;
        Stmt s = mk(Stmt::Block);
        if (at("(")) { size_t c = matchForward(t, p); collectCalls(t, p + 1, c, s.body); p = c + 1; }
        Stmt br = mk(Stmt::Branch);
        Stmt thenS = statement();
        bool thenReturns = thenS.returns;
        br.body.push_back(std::move(thenS));
        bool hasElse = false, elseReturns = false;
        if (at("else")) {
            ++p;
            hasElse = true;
            Stmt elseS = statement();
            elseReturns = elseS.returns;
            br.body.push_back(std::move(elseS));
        } else {
            br.body.push_back(mk(Stmt::Decl));
        }
        s.body.push_back(std::move(br));
        s.returns = hasElse && thenReturns && elseReturns;
        s.guardReturn = !hasElse && thenReturns;
        return s;
    }

    void resolveLoop(Range init, Range cond, Range incr, Range body, bool isFor, LoopInfo& li, int line) {
        std::vector<std::string> cands;
        auto addIds = [&](Range r) {
            for (size_t k = r.b; k < r.e; ++k) {
                const Token& x = t[k];
                if (x.kind != Token::Id || isKeyword(x.text)) continue;
                if (k + 1 < r.e && t[k + 1].text == "(") continue;
                if (k > r.b && (t[k - 1].text == "." || t[k - 1].text == "->" || t[k - 1].text == "::")) continue;
                if (std::find(cands.begin(), cands.end(), x.text) == cands.end()) cands.push_back(x.text);
            }
        };
        addIds(incr);
        addIds(cond);
        li = LoopInfo();
        for (const std::string& v : cands) {
            LoopInfo tmp;
            tmp.add = 0;
            bool f1 = analyzeUpdate(t, incr.b, incr.e, v, halved, tmp);
            bool f2 = analyzeUpdate(t, body.b, body.e, v, halved, tmp);
            if (!f1 && !f2) continue;
            li = tmp;
            bool boundConst = false;
            analyzeCond(t, cond, v, li, boundConst);
            bool startConst = false;
            if (isFor)
                for (size_t k = init.b; k + 2 < init.e + 1 && k + 1 < init.e; ++k)
                    if (t[k].text == v && t[k + 1].text == "=" && k + 2 < init.e &&
                        t[k + 2].kind == Token::Num && (k + 3 >= init.e || t[k + 3].text == ",")) {
                        startConst = true;
                        li.sval = numVal(t[k + 2]);
                    }
            li.condDependsOnN = !(boundConst && startConst);
            return;
        }
        warn("line " + std::to_string(line) + ": couldn't identify the loop variable; assuming O(n) iterations");
        li.add = 1;
    }

    Stmt loopStmt(int line) { Stmt s = mk(Stmt::Loop); s.line = line; return s; }

    Stmt forLoop() {
        int line = t[p].line;
        ++p;
        size_t open = p, close = matchForward(t, open);
        std::vector<size_t> semis;
        int d = 0;
        for (size_t k = open + 1; k < close; ++k) {
            if (isOpen(t[k].text)) ++d;
            else if (isClose(t[k].text)) --d;
            else if (t[k].text == ";" && d == 0) semis.push_back(k);
        }
        p = close + 1;
        size_t bb = p;
        Stmt body = statement();
        size_t be = p;
        Stmt s = loopStmt(line);
        if (semis.size() == 2) {
            resolveLoop({open + 1, semis[0]}, {semis[0] + 1, semis[1]}, {semis[1] + 1, close}, {bb, be}, true, s.loop, line);
        } else {
            s.loop = LoopInfo();   // range-for: one pass over the container
        }
        collectCalls(t, open + 1, close, s.body);
        s.body.push_back(std::move(body));
        return s;
    }

    Stmt whileLoop() {
        int line = t[p].line;
        ++p;
        size_t open = p, close = matchForward(t, open);
        p = close + 1;
        size_t bb = p;
        Stmt body = statement();
        size_t be = p;
        Stmt s = loopStmt(line);
        resolveLoop({0, 0}, {open + 1, close}, {0, 0}, {bb, be}, false, s.loop, line);
        collectCalls(t, open + 1, close, s.body);
        s.body.push_back(std::move(body));
        return s;
    }

    Stmt doWhile() {
        int line = t[p].line;
        ++p;
        size_t bb = p;
        Stmt body = statement();
        size_t be = p;
        Stmt s = loopStmt(line);
        if (at("while")) {
            ++p;
            size_t open = p, close = matchForward(t, open);
            p = close + 1;
            if (at(";")) ++p;
            resolveLoop({0, 0}, {open + 1, close}, {0, 0}, {bb, be}, false, s.loop, line);
            collectCalls(t, open + 1, close, s.body);
        }
        s.body.push_back(std::move(body));
        return s;
    }
};

// ======================= File -> Program =======================
static Program parseSource(const std::string& src) {
    Toks t = lex(src);
    Program prog;
    size_t i = 0;
    while (i < t.size()) {
        if (t[i].text == "{" && i > 0) {
            size_t j = i - 1;
            while (j > 0 && (t[j].text == "const" || t[j].text == "noexcept" ||
                             t[j].text == "override" || t[j].text == "final")) --j;
            if (t[j].text == ")") {
                size_t open = matchBackward(t, j);
                if (open != NPOS && open > 0 && t[open - 1].kind == Token::Id && !isKeyword(t[open - 1].text)) {
                    std::string name = t[open - 1].text;
                    size_t end = matchForward(t, i);

                    std::set<std::string> params;
                    for (Range r : splitTopLevel(t, open + 1, j, ",")) {
                        size_t eq = r.e;
                        for (size_t k = r.b; k < r.e; ++k) if (t[k].text == "=") { eq = k; break; }
                        for (size_t k = eq; k-- > r.b;)
                            if (t[k].kind == Token::Id && !isKeyword(t[k].text)) { params.insert(t[k].text); break; }
                    }

                    Parser ps(t);
                    ps.halved = computeHalved(t, i, end);
                    ps.p = i;
                    auto fn = std::make_unique<Stmt>();
                    fn->kind = Stmt::Function;
                    fn->name = name;
                    fn->line = t[open - 1].line;
                    fn->body.push_back(ps.compound());
                    fn->fn = computeRecInfo(t, params, name, i, end, ps.halved);
                    if (!prog.functions.count(name)) {
                        prog.functions[name] = fn.get();
                        prog.owned.push_back(std::move(fn));
                    }
                    i = end + 1;
                    continue;
                }
            }
        }
        ++i;
    }
    return prog;
}

// ======================= main =======================
int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <source-file> <function-name>\n";
        return 1;
    }
    std::ifstream in(argv[1]);
    if (!in) {
        std::cerr << "Can't open " << argv[1] << "\n";
        return 1;
    }
    std::stringstream ss;
    ss << in.rdbuf();

    Program prog = parseSource(ss.str());
    auto it = prog.functions.find(argv[2]);
    if (it == prog.functions.end()) {
        std::cerr << "Function '" << argv[2] << "' not found in " << argv[1] << ".\nFound:";
        for (auto& kv : prog.functions) std::cerr << " " << kv.first;
        std::cerr << "\n";
        return 1;
    }

    Context ctx{&prog, {}, {}, {}, {}};
    Complexity c = traverse(*it->second, ctx);
    std::cout << argv[2] << ": " << c.str() << "\n";
    for (const auto& w : g_warnings) std::cout << "  note: " << w << "\n";
    return 0;
}
