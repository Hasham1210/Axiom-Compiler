// Axiom static semantic analysis.
//
// The checks run INSIDE the recursive-descent parser (syntax-directed, one pass): every
// expression rule returns the type of what it parsed, and declarations go into the symbol
// table as the parser meets them. This file holds the helpers the grammar rules call.
#pragma once
#include "lexer.hpp"
#include "symboltable.hpp"
#include <algorithm>
#include <iostream>
#include <set>
#include <string>
#include <vector>

// ---------------------------------------------------------------- shared types
struct Val   { DataType t; std::string lit; };                    // type of an expression (+ its text if it is a plain literal)
struct ParamInfo { DataType type; std::string name; int line, col; };
struct SemError { int line, col; std::string msg; };

// ---------------------------------------------------------------- state
SymbolTable table;
std::vector<SemError> semErrors;
DataType   curReturn;                 // return type of the function being checked
bool       inMain = false;
int        mainCount = 0;
std::string ctx;                      // open breakable statements: 'L' = loop, 'S' = choose

struct SwitchInfo { DataType type; std::set<std::string> seen; bool hasDefault = false, sawBreak = false, lastReturns = false; };
std::vector<SwitchInfo> switchStack;

// Resets all semantic information before starting a new compilation or analysis
void resetSemantic() {
    table = SymbolTable();
    semErrors.clear();
    curReturn = DataType(); inMain = false; mainCount = 0; ctx.clear(); switchStack.clear();
}

void semError(int line, int col, const std::string& msg) {
    for (const SemError& e : semErrors) if (e.line == line && e.col == col && e.msg == msg) return;
    semErrors.push_back({line, col, msg});
}
void semError(const Token& at, const std::string& msg) { semError(at.line, at.col, msg); }

// ---------------------------------------------------------------- RAII helpers
// (the parser throws on a syntax error, so scopes must close themselves while unwinding)
struct ScopeGuard {
    bool on;
    explicit ScopeGuard(bool enter = true) : on(enter) { 
        if (on) table.enterScope(); 
    }
    ~ScopeGuard() {
         if (on) table.exitScope(); 
        }
};
struct Breakable {
    explicit Breakable(char kind) { ctx.push_back(kind); }
    ~Breakable() { ctx.pop_back(); }
};
struct SwitchFrame {
    explicit SwitchFrame(const DataType& t) { switchStack.push_back(SwitchInfo{t, {}, false, false, false}); ctx.push_back('S'); }
    ~SwitchFrame() { switchStack.pop_back(); ctx.pop_back(); }
};

// ---------------------------------------------------------------- type helpers
DataType T(const std::string& base) { DataType t; t.base = base; return t; }
bool bad(const DataType& t)     { return t.base == "?"; }
bool numeric(const DataType& t) { return t.base == "number" || t.base == "dottednumber"; }
bool isZero(const std::string& c) { return !c.empty() && c.find_first_not_of("-0.") == std::string::npos; }

// Can a value of type `from` be stored in a place of type `to`?
bool assignable(const DataType& to, const DataType& from) {
    if (bad(to) || bad(from)) return true;
    if (to.base == "array")   return false;
    if (from.base == "null")  return to.base == "word" || to.base == "vector" || to.base == "align" ||
                                     to.base == "pair" || to.base == "join";
    if (from.base == "list") {                       // ( )  or  (a, b, c)
        if (to.base == "vector" || to.base == "align") {
            for (const DataType& e : from.args) if (!assignable(to.args[0], e)) return false;
            return true;
        }
        if (to.base == "pair") return from.args.empty();
        if (to.base == "join") {
            if (from.args.empty()) return true;
            if (from.args.size() != to.args.size()) return false;
            for (size_t i = 0; i < to.args.size(); i++) if (!assignable(to.args[i], from.args[i])) return false;
            return true;
        }
        return false;
    }
    return to == from || (to.base == "dottednumber" && from.base == "number");
}

// Result type of  a op b.  ok = false if the operator cannot be used with these types.
DataType binaryType(const std::string& o, const DataType& a, const DataType& b, bool& ok) {
    bool relation = o == "<" || o == ">" || o == "<=" || o == ">=";
    bool logical  = o == "and" || o == "or" || o == "chkEqual" || relation;
    DataType fallback = logical ? T("flag") : T("?");
    ok = true;
    if (bad(a) || bad(b)) return fallback;
    bool bothNum = numeric(a) && numeric(b);
    DataType wider = (a.base == "dottednumber" || b.base == "dottednumber") ? T("dottednumber") : T("number");
    if (o == "or" || o == "and") { if (a.base == "flag" && b.base == "flag") return a; }
    else if (o == "chkEqual")    { if (bothNum || (a.base != "array" && (assignable(a, b) || assignable(b, a)))) return T("flag"); }
    else if (relation)           { if (bothNum || (a == b && (a.base == "char" || a.base == "word"))) return T("flag"); }
    else if (o == "+") {
        if (bothNum) return wider;
        if ((a.base == "word" && (b.base == "word" || b.base == "char")) || (a.base == "char" && b.base == "word")) return T("word");
    }
    else if (o == "-" || o == "*" || o == "/") { if (bothNum) return wider; }
    else { if (a.base == "number" && b.base == "number") return a; }       // % & ^ << >>
    ok = false;
    return fallback;
}

// ---------------------------------------------------------------- declarations and lookups
Symbol* declareName(const std::string& name, int line, int col, Kind kind, const DataType& type) {
    if (type.base == "non" && kind != Kind::FUNCTION)
        semError(line, col, "'" + name + "' cannot have type 'non'");
    Symbol* s = table.declare(Symbol{name, kind, type, 0, line, col, {}, {}});
    if (!s) semError(line, col, "'" + name + "' is already declared in this block");
    return s;
}
Symbol* declareVar(const Token& id, const DataType& t, Kind k = Kind::VARIABLE) {
    return declareName(id.lexeme, id.line, id.col, k, t);
}

Symbol* declareFunction(const Token& name, const DataType& ret, const std::vector<ParamInfo>& ps) {
    Symbol* s = declareName(name.lexeme, name.line, name.col, Kind::FUNCTION, ret);
    if (s) for (const ParamInfo& p : ps) s->params.push_back(p.type);
    return s;
}

// Opens the scope of a function: parameters and body share ONE block.
struct FunctionFrame {
    DataType savedReturn; bool savedMain;
    FunctionFrame(const DataType& ret, bool isMain, const std::vector<ParamInfo>& ps) {
        savedReturn = curReturn; savedMain = inMain;
        curReturn = ret; inMain = isMain;
        table.enterScope();
        for (const ParamInfo& p : ps) declareName(p.name, p.line, p.col, Kind::PARAMETER, p.type);
    }
    ~FunctionFrame() { table.exitScope(); curReturn = savedReturn; inMain = savedMain; }
};

// A name used as a variable.
DataType variableType(const Token& id) {
    Symbol* s = table.find(id.lexeme);
    if (!s) { semError(id, "'" + id.lexeme + "' is not declared"); return T("?"); }
    if (s->kind == Kind::FUNCTION || s->kind == Kind::STRUCT) {
        semError(id, "'" + id.lexeme + "' is a " + (s->kind == Kind::FUNCTION ? "function" : "struct") + ", not a variable");
        return T("?");
    }
    return s->type;
}

// make StructName var ;;
DataType structType(const Token& name) {
    Symbol* s = table.find(name.lexeme);
    if (!s || s->kind != Kind::STRUCT) { semError(name, "struct '" + name.lexeme + "' is not declared"); return T("?"); }
    DataType t = T("struct");
    t.name = name.lexeme;
    return t;
}

DataType callCheck(const Token& id, const std::vector<Val>& given) {
    Symbol* s = table.find(id.lexeme);
    if (!s) { semError(id, "function '" + id.lexeme + "' is not declared"); return T("?"); }
    if (s->kind != Kind::FUNCTION) { semError(id, "'" + id.lexeme + "' is not a function"); return T("?"); }
    if (given.size() != s->params.size())
        semError(id, "'" + id.lexeme + "' takes " + std::to_string(s->params.size()) + " argument(s), but " +
                     std::to_string(given.size()) + " given");
    else
        for (size_t i = 0; i < given.size(); i++)
            if (!assignable(s->params[i], given[i].t))
                semError(id, "argument " + std::to_string(i + 1) + " of '" + id.lexeme + "' must be " +
                             s->params[i].str() + ", not " + given[i].t.str());
    return s->type;
}

// Access:  t{index}  or  t.field
DataType indexType(const Token& at, const DataType& t, const DataType& index) {
    DataType want = T("number"), result = T("?");
    if (t.base == "array" || t.base == "vector") result = t.args[0];
    else if (t.base == "word") result = T("char");
    else if (t.base == "pair") { want = t.args[0]; result = t.args[1]; }
    else if (!bad(t)) semError(at, "a value of type " + t.str() + " cannot be indexed");
    if (!bad(t) && !bad(result) && !assignable(want, index))
        semError(at, "index must be " + want.str() + ", not " + index.str());
    return result;
}
DataType fieldType(const Token& field, const DataType& t) {
    if (bad(t)) return T("?");
    if (t.base != "struct") { semError(field, "'." + field.lexeme + "' used on " + t.str() + ", which is not a struct"); return T("?"); }
    Symbol* s = table.find(t.name);
    if (s && s->kind == Kind::STRUCT)
        for (auto& f : s->fields) if (f.first == field.lexeme) return f.second;
    semError(field, "struct '" + t.name + "' has no field '" + field.lexeme + "'");
    return T("?");
}

// ---------------------------------------------------------------- expressions
Val literalVal(const Token& tk, const std::string& sym) {
    if (sym == "NUMBER")       return {T("number"), tk.lexeme};
    if (sym == "DOTTEDNUMBER") return {T("dottednumber"), tk.lexeme};
    if (sym == "WORD")         return {T("word"), tk.lexeme};
    if (sym == "CHAR") {
        // the lexer accepts any run of characters between quotes; "exactly one" is checked here
        size_t len = tk.lexeme.size() - 2;
        if (!(len == 1 || (len == 2 && tk.lexeme[1] == '\\')))
            semError(tk, "a char literal must hold exactly one character: " + tk.lexeme);
        return {T("char"), tk.lexeme};
    }
    if (sym == "Null") return {T("null"), ""};
    return {T("flag"), tk.lexeme};                  // true / false
}

Val binaryOp(const Token& op, const Val& a, const Val& b) {
    const std::string& o = op.lexeme;
    if ((o == "/" || o == "%") && isZero(b.lit)) semError(op, "division by zero");
    bool ok;
    DataType t = binaryType(o, a.t, b.t, ok);
    if (!ok) semError(op, "operator '" + o + "' cannot be applied to " + a.t.str() + " and " + b.t.str());
    return {t, ""};
}

Val unaryOp(const Token& op, const Val& v) {
    const std::string& o = op.lexeme;
    bool ok = o == "not" ? v.t.base == "flag" : o == "~" ? v.t.base == "number" : numeric(v.t);
    if (!ok && !bad(v.t)) semError(op, "operator '" + o + "' cannot be applied to " + v.t.str());
    if (o == "not") return {T("flag"), ""};
    return {v.t, (o == "-" && !v.lit.empty() && v.lit[0] != '\'' && v.lit[0] != '"') ? "-" + v.lit : ""};
}

Val ternaryType(const Token& q, const Val& c, const Val& a, const Val& b) {
    if (!assignable(T("flag"), c.t)) semError(q, "condition of '?:' must be flag, not " + c.t.str());
    if (assignable(a.t, b.t)) return {bad(a.t) ? b.t : a.t, ""};
    if (assignable(b.t, a.t)) return {b.t, ""};
    semError(q, "the two results of '?:' differ: " + a.t.str() + " and " + b.t.str());
    return {T("?"), ""};
}

// ---------------------------------------------------------------- statements
void checkCondition(const Token& at, const DataType& t, const std::string& where) {
    if (!assignable(T("flag"), t)) semError(at, "condition of '" + where + "' must be flag, not " + t.str());
}

void checkAssign(const Token& op, const DataType& to, const Val& v) {
    if (op.lexeme == ":=") {
        if (!assignable(to, v.t)) semError(op, "cannot assign " + v.t.str() + " to " + to.str());
        return;
    }
    std::string o = op.lexeme.substr(0, 1);                    // +:=  means  to := to + value
    if ((o == "/" || o == "%") && isZero(v.lit)) semError(op, "division by zero");
    bool ok;
    DataType result = binaryType(o, to, v.t, ok);
    if (!ok) semError(op, "operator '" + op.lexeme + "' cannot be applied to " + to.str() + " and " + v.t.str());
    else if (!assignable(to, result)) semError(op, "'" + op.lexeme + "' would store " + result.str() + " in " + to.str());
}

void checkStep(const Token& op, const DataType& t) {           // inc / dec
    if (!bad(t) && !numeric(t) && t.base != "char") semError(op, "'" + op.lexeme + "' cannot be applied to " + t.str());
}

void checkSize(const Token& id, const Val& size) {             // number arr(size);;
    if (!assignable(T("number"), size.t)) semError(id, "size of '" + id.lexeme + "' must be number, not " + size.t.str());
    if (!size.lit.empty() && (size.lit[0] == '-' || isZero(size.lit)))
        semError(id, "size of '" + id.lexeme + "' must be greater than 0");
}

void checkInput(const Token& id) {
    DataType t = variableType(id);
    if (!bad(t) && !numeric(t) && t.base != "char" && t.base != "word" && t.base != "flag")
        semError(id, "cannot read input into " + t.str());
}

void checkPrint(const Token& at, const std::vector<Val>& args) {
    for (const Val& v : args) if (v.t.base == "non") semError(at, "cannot print a 'non' value");
}

void checkReturn(const Token& at, const DataType* t) {
    if (!t) {
        if (curReturn.base != "non" && !inMain) semError(at, "'return' needs a value of type " + curReturn.str());
    } else if (curReturn.base == "non") semError(at, "a 'non' function cannot return a value");
    else if (!assignable(curReturn, *t)) semError(at, "return type must be " + curReturn.str() + ", not " + t->str());
}

void checkBreak(const Token& at) {
    if (ctx.empty()) { semError(at, "'break' is only allowed inside a loop or 'choose'"); return; }
    if (ctx.back() == 'S') switchStack.back().sawBreak = true;
}
void checkContinue(const Token& at) {
    if (ctx.find('L') == std::string::npos) semError(at, "'continue' is only allowed inside a loop");
}

// choose ( expr ) [ case ... default ... ]
DataType switchType(const Token& at, const DataType& t) {
    if (!bad(t) && t.base != "number" && t.base != "char" && t.base != "word") {
        semError(at, "'choose' needs a number, char or word, not " + t.str());
        return T("?");
    }
    return t;
}
void checkCase(const Token& at, size_t sw, const Val& v) {
    SwitchInfo& s = switchStack[sw];
    if (!assignable(s.type, v.t)) semError(at, "case value is " + v.t.str() + " but 'choose' is on " + s.type.str());
    if (v.lit.empty()) semError(at, "case value must be a constant");
    else if (!s.seen.insert(v.lit).second) semError(at, "duplicate case value " + v.lit);
}
void checkDefault(const Token& at, size_t sw) {
    if (switchStack[sw].hasDefault) semError(at, "'choose' has more than one 'default'");
    switchStack[sw].hasDefault = true;
}

// ---------------------------------------------------------------- report
// Returns the number of semantic errors. Prints the symbol table and the errors.
size_t semanticReport(bool syntaxOk) {
    if (syntaxOk && mainCount == 0) semError(1, 1, "the program has no 'mainClass'");
    std::stable_sort(semErrors.begin(), semErrors.end(), [](const SemError& a, const SemError& b) {
        return a.line != b.line ? a.line < b.line : a.col < b.col;
    });
    table.print();
    std::fflush(stdout);
    if (semErrors.empty()) { std::cout << "\nNo semantic errors found.\n"; return 0; }
    std::cout << "\n";
    int n = 1;
    for (const SemError& e : semErrors)
        std::cout << n++ << ". Semantic error at line " << e.line << ", column " << e.col << ": " << e.msg << "\n";
    std::cout << "Total semantic errors: " << semErrors.size() << "\n";
    return semErrors.size();
}
