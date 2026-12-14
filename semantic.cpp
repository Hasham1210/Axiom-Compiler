#include "semantic.hpp"
#include "symboltable.hpp"
#include <algorithm>
#include <iostream>
#include <set>

namespace {
using std::string;
using std::vector;

DataType T(const string& base) { DataType t; t.base = base; return t; }
bool bad(const DataType& t)     { return t.base == "?"; }
bool numeric(const DataType& t) { return t.base == "number" || t.base == "dottednumber"; }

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

class Checker {
    const vector<Node>& tree;
    SymbolTable table;
    struct Error { int line, col; string msg; };
    vector<Error> errors;
    DataType returnType;          // of the function being checked
    bool inMain = false;
    int loops = 0, switches = 0, mains = 0;

    // ------------------------------------------------------------ tree helpers
    const Node& kid(const Node& n, size_t i) const { return tree[n.kids[i]]; }
    bool has(const Node& n) const { return !n.kids.empty(); }
    void leaves(const Node& n, vector<const Node*>& out) const {
        static const std::set<string> mayBeEmpty = {"TernaryOpt","OrRest","AndRest","BitRest","EqRest","RelRest",
                                                    "AddRest","MulRest","Access","ArgsTail"};
        if (n.kids.empty()) { if (!mayBeEmpty.count(n.kind)) out.push_back(&n); return; }
        for (int k : n.kids) leaves(tree[k], out);
    }
    // the literal an expression consists of ("5", "-1", "'a'"), or "" if it is not a constant
    string constant(const Node& n) const {
        static const std::set<string> lit = {"NUMBER","DOTTEDNUMBER","WORD","CHAR","true","false"};
        vector<const Node*> l;
        leaves(n, l);
        if (l.size() == 1 && lit.count(l[0]->kind)) return l[0]->text;
        if (l.size() == 2 && l[0]->kind == "-" && lit.count(l[1]->kind)) return "-" + l[1]->text;
        return "";
    }
    static bool isZero(const string& c) { return !c.empty() && c.find_first_not_of("-0.") == string::npos; }

    void error(const Node& at, const string& msg) { errors.push_back({at.line, at.col, msg}); }

    // ------------------------------------------------------------ declarations
    DataType typeOf(const Node& n) {                    // n = Type
        const Node& first = kid(n, 0);
        DataType t = T(first.kind);
        for (int k : n.kids)
            if (tree[k].kind == "Type") t.args.push_back(typeOf(tree[k]));
            else if (tree[k].kind == "TypeTail") addTail(tree[k], t.args);
        for (const DataType& a : t.args) if (a.base == "non") error(first, "'non' cannot be an element type");
        return t;
    }
    void addTail(const Node& n, vector<DataType>& out) {
        if (!has(n)) return;
        out.push_back(typeOf(kid(n, 1)));
        addTail(kid(n, 2), out);
    }

    Symbol* declare(const Node& id, Kind kind, const DataType& type) {
        if (type.base == "non" && kind != Kind::FUNCTION && kind != Kind::STRUCT)
            error(id, "'" + id.text + "' cannot have type 'non'");
        Symbol* s = table.insert(Symbol{id.text, kind, type, 0, id.line, id.col, {}, {}});
        if (!s) error(id, "'" + id.text + "' is already declared in this block");
        return s;
    }

    // Looks up a name used as a variable and returns its type.
    DataType variable(const Node& id) {
        Symbol* s = table.lookup(id.text);
        if (!s) { error(id, "'" + id.text + "' is not declared"); return T("?"); }
        if (s->kind == Kind::FUNCTION || s->kind == Kind::STRUCT) {
            error(id, "'" + id.text + "' is a " + (s->kind == Kind::FUNCTION ? "function" : "struct") + ", not a variable");
            return T("?");
        }
        return s->type;
    }

    // Access → { Expr } Access | . ID Access | ε
    DataType access(const Node& n, DataType t) {
        if (!has(n)) return t;
        if (kid(n, 0).kind == "{") {
            DataType i = expr(kid(n, 1));
            DataType want = T("number"), result = T("?");
            if (t.base == "array" || t.base == "vector") result = t.args[0];
            else if (t.base == "word") result = T("char");
            else if (t.base == "pair") { want = t.args[0]; result = t.args[1]; }
            else if (!bad(t)) error(kid(n, 0), "a value of type " + t.str() + " cannot be indexed");
            if (!bad(t) && !bad(result) && !assignable(want, i))
                error(kid(n, 0), "index must be " + want.str() + ", not " + i.str());
            return access(kid(n, 3), result);
        }
        const Node& field = kid(n, 1);
        DataType result = T("?");
        if (t.base == "struct") {
            Symbol* s = table.lookup(t.name);
            if (s && s->kind == Kind::STRUCT)
                for (auto& f : s->fields) if (f.first == field.text) result = f.second;
            if (bad(result)) error(field, "struct '" + t.name + "' has no field '" + field.text + "'");
        } else if (!bad(t)) error(field, "'." + field.text + "' used on " + t.str() + ", which is not a struct");
        return access(kid(n, 2), result);
    }

    // ------------------------------------------------------------ expressions
    void args(const Node& n, vector<DataType>& out) {   // Args or ArgsTail
        if (!has(n)) return;
        size_t i = n.kind == "ArgsTail" ? 1 : 0;
        out.push_back(expr(kid(n, i)));
        args(kid(n, i + 1), out);
    }

    DataType call(const Node& id, const Node& argNode) {
        vector<DataType> given;
        args(argNode, given);
        Symbol* s = table.lookup(id.text);
        if (!s) { error(id, "function '" + id.text + "' is not declared"); return T("?"); }
        if (s->kind != Kind::FUNCTION) { error(id, "'" + id.text + "' is not a function"); return T("?"); }
        if (given.size() != s->params.size())
            error(id, "'" + id.text + "' takes " + std::to_string(s->params.size()) + " argument(s), but " +
                      std::to_string(given.size()) + " given");
        else
            for (size_t i = 0; i < given.size(); i++)
                if (!assignable(s->params[i], given[i]))
                    error(id, "argument " + std::to_string(i + 1) + " of '" + id.text + "' must be " +
                              s->params[i].str() + ", not " + given[i].str());
        return s->type;
    }

    // Type of  left op right
    DataType binary(const Node& op, const DataType& a, const DataType& b) {
        const string& o = op.kind;
        bool relation = o == "<" || o == ">" || o == "<=" || o == ">=";
        if (bad(a) || bad(b)) return (relation || o == "chkEqual" || o == "and" || o == "or") ? T("flag") : T("?");
        bool bothNum = numeric(a) && numeric(b);
        DataType wider = (a.base == "dottednumber" || b.base == "dottednumber") ? T("dottednumber") : T("number");
        if (o == "or" || o == "and") { if (a.base == "flag" && b.base == "flag") return a; }
        else if (o == "chkEqual")    { if (bothNum || (a.base != "array" && (assignable(a, b) || assignable(b, a)))) return T("flag"); }
        else if (relation)           { if (bothNum || (a == b && (a.base == "char" || a.base == "word"))) return T("flag"); }
        else if (o == "+") {
            if (bothNum) return wider;
            if ((a.base == "word" && (b.base == "word" || b.base == "char")) ||
                (a.base == "char" && b.base == "word")) return T("word");
        }
        else if (o == "-" || o == "*" || o == "/") { if (bothNum) return wider; }
        else { if (a.base == "number" && b.base == "number") return a; }      // % & ^ << >>
        error(op, "operator '" + o + "' cannot be applied to " + a.str() + " and " + b.str());
        return (relation || o == "chkEqual" || o == "and" || o == "or") ? T("flag") : T("?");
    }

    // XExpr → operand XRest        XRest → op operand XRest | ε
    DataType level(const Node& n) {
        DataType left = expr(kid(n, 0));
        for (const Node* rest = &kid(n, 1); has(*rest); rest = &kid(*rest, 2)) {
            const Node* op = &kid(*rest, 0);
            if (has(*op)) op = &kid(*op, 0);                     // BitOp, RelOp, AddOp, MulOp
            DataType right = expr(kid(*rest, 1));
            if ((op->kind == "/" || op->kind == "%") && isZero(constant(kid(*rest, 1))))
                error(*op, "division by zero");
            left = binary(*op, left, right);
        }
        return left;
    }

    DataType expr(const Node& n) {
        const string& k = n.kind;
        if (k == "Expr") {
            DataType c = expr(kid(n, 0));
            const Node& t = kid(n, 1);
            if (!has(t)) return c;
            if (!assignable(T("flag"), c)) error(kid(t, 0), "condition of '?:' must be flag, not " + c.str());
            DataType a = expr(kid(t, 1)), b = expr(kid(t, 3));
            if (assignable(a, b)) return bad(a) ? b : a;
            if (assignable(b, a)) return b;
            error(kid(t, 0), "the two results of '?:' differ: " + a.str() + " and " + b.str());
            return T("?");
        }
        if (k == "Unary") {
            if (n.kids.size() == 1) return expr(kid(n, 0));
            const Node& op = kid(n, 0);
            DataType t = expr(kid(n, 1));
            bool ok = op.kind == "not" ? t.base == "flag" : op.kind == "~" ? t.base == "number" : numeric(t);
            if (!ok && !bad(t)) error(op, "operator '" + op.kind + "' cannot be applied to " + t.str());
            return op.kind == "not" ? T("flag") : t;
        }
        if (k == "Primary") {
            const Node& f = kid(n, 0);
            if (f.kind == "NUMBER")       return T("number");
            if (f.kind == "DOTTEDNUMBER") return T("dottednumber");
            if (f.kind == "WORD")         return T("word");
            if (f.kind == "CHAR") {
                // the lexer accepts any run of characters between quotes; exactly one is checked here
                size_t len = f.text.size() - 2;
                if (!(len == 1 || (len == 2 && f.text[1] == '\\')))
                    error(f, "a char literal must hold exactly one character: " + f.text);
                return T("char");
            }
            if (f.kind == "true" || f.kind == "false") return T("flag");
            if (f.kind == "Null") return T("null");
            if (f.kind == "ID") {
                const Node& tail = kid(n, 1);                    // PrimaryTail → ( Args ) | Access
                if (kid(tail, 0).kind == "(") return call(f, kid(tail, 1));
                return access(kid(tail, 0), variable(f));
            }
            const Node& p = kid(n, 1);                           // ParenBody → ) | Expr ArgsTail )
            DataType list = T("list");
            if (kid(p, 0).kind == ")") return list;
            DataType first = expr(kid(p, 0));
            list.args.push_back(first);
            args(kid(p, 1), list.args);
            return list.args.size() == 1 ? first : list;
        }
        return level(n);
    }

    void condition(const Node& e, const string& where) {
        DataType t = expr(e);
        if (!assignable(T("flag"), t)) error(e, "condition of '" + where + "' must be flag, not " + t.str());
    }

    // ------------------------------------------------------------ statements
    void assign(const Node& op, const DataType& to, const Node& value) {
        DataType from = expr(value);
        if (op.kind == ":=") {
            if (!assignable(to, from)) error(op, "cannot assign " + from.str() + " to " + to.str());
            return;
        }
        string o = op.kind.substr(0, 1);                         // +:=  means  to := to + from
        if ((o == "/" || o == "%") && isZero(constant(value))) error(op, "division by zero");
        Node plain{o, o, op.line, op.col, {}};
        DataType result = binary(plain, to, from);
        if (!assignable(to, result)) error(op, "'" + op.kind + "' would store " + result.str() + " in " + to.str());
    }
    void step(const Node& op, const DataType& t) {               // inc / dec
        if (!bad(t) && !numeric(t) && t.base != "char") error(op, "'" + op.kind + "' cannot be applied to " + t.str());
    }
    void idEnd(const Node& n, const DataType& target) {          // IdEnd → AssignOp Expr | inc | dec
        if (kid(n, 0).kind == "AssignOp") assign(kid(kid(n, 0), 0), target, kid(n, 1));
        else step(kid(n, 0), target);
    }

    void varDecl(const Node& n) {
        if (kid(n, 0).kind == "make") {                          // make StructName var ;;
            const Node& sname = kid(n, 1);
            Symbol* s = table.lookup(sname.text);
            DataType t = T("?");
            if (!s || s->kind != Kind::STRUCT) error(sname, "struct '" + sname.text + "' is not declared");
            else { t = T("struct"); t.name = sname.text; }
            declare(kid(n, 2), Kind::VARIABLE, t);
            return;
        }
        DataType t = typeOf(kid(n, 0));
        const Node& id = kid(n, 1);
        const Node& tail = kid(n, 2);
        // the value is checked BEFORE the name is declared, so  number x := x;;  is an error
        if (has(tail) && kid(tail, 0).kind == ":=") assign(kid(tail, 0), t, kid(tail, 1));
        else if (has(tail)) {                                    // ( size )
            DataType size = expr(kid(tail, 1));
            if (!assignable(T("number"), size)) error(id, "size of '" + id.text + "' must be number, not " + size.str());
            string c = constant(kid(tail, 1));
            if (!c.empty() && (c[0] == '-' || isZero(c))) error(id, "size of '" + id.text + "' must be greater than 0");
            if (t.base != "vector") { DataType a = T("array"); a.args.push_back(t); t = a; }
        }
        declare(id, Kind::VARIABLE, t);
    }

    void block(const Node& n) {                                  // Block → [ StmtList ]
        table.enterBlock();
        stmts(kid(n, 1));
        table.exitBlock();
    }

    void stmts(const Node& n) {                                  // StmtList → Stmt StmtList | ε
        for (const Node* p = &n; has(*p); p = &kid(*p, 1)) stmt(kid(*p, 0));
    }

    void stmt(const Node& s) {
        const Node& n = kid(s, 0);
        const string& k = n.kind;
        if (k == "VarDecl") varDecl(n);
        else if (k == "Block") block(n);
        else if (k == "IdStmt") {
            const Node& id = kid(n, 0);
            const Node& tail = kid(n, 1);
            if (kid(tail, 0).kind == "(") call(id, kid(tail, 1));
            else idEnd(kid(tail, 1), access(kid(tail, 0), variable(id)));
        }
        else if (k == "inc" || k == "dec") step(n, variable(kid(s, 1)));
        else if (k == "break")    { if (!loops && !switches) error(n, "'break' is only allowed inside a loop or 'choose'"); }
        else if (k == "continue") { if (!loops) error(n, "'continue' is only allowed inside a loop"); }
        else if (k == "PrintStmt") {
            vector<DataType> a;
            args(kid(n, 2), a);
            for (const DataType& t : a) if (t.base == "non") error(kid(n, 0), "cannot print a 'non' value");
        }
        else if (k == "InputStmt") {
            DataType t = variable(kid(n, 2));
            if (!bad(t) && !numeric(t) && t.base != "char" && t.base != "word" && t.base != "flag")
                error(kid(n, 2), "cannot read input into " + t.str());
        }
        else if (k == "IfStmt") ifStmt(n);
        else if (k == "TryStmt") { block(kid(n, 1)); block(kid(n, 3)); }
        else if (k == "SwitchStmt") switchStmt(n);
        else if (k == "LoopStmt") loopStmt(kid(n, 1));
        else if (k == "ReturnStmt") {
            const Node& at = kid(n, 0);
            const Node& v = kid(n, 1);
            if (!has(v)) { if (returnType.base != "non" && !inMain) error(at, "'return' needs a value of type " + returnType.str()); }
            else {
                DataType t = expr(kid(v, 0));
                if (returnType.base == "non") error(at, "a 'non' function cannot return a value");
                else if (!assignable(returnType, t)) error(at, "return type must be " + returnType.str() + ", not " + t.str());
            }
        }
    }

    void ifStmt(const Node& n) {
        condition(kid(n, 2), "chk");
        block(kid(n, 4));
        const Node& e = kid(n, 5);                               // ElsePart → otherwise ElseBody | ε
        if (!has(e)) return;
        const Node& body = kid(kid(e, 1), 0);
        if (body.kind == "Block") block(body); else ifStmt(body);
    }

    void switchStmt(const Node& n) {
        DataType t = expr(kid(n, 2));
        if (!bad(t) && t.base != "number" && t.base != "char" && t.base != "word") {
            error(kid(n, 0), "'choose' needs a number, char or word, not " + t.str());
            t = T("?");
        }
        std::set<string> seen;
        table.enterBlock();
        switches++;
        for (const Node* list = &kid(n, 5); has(*list); list = &kid(*list, 1)) {
            const Node& c = kid(*list, 0);
            const Node& word = kid(c, 0);
            if (word.kind == "default") {
                if (!seen.insert("default").second) error(word, "'choose' has more than one 'default'");
                stmts(kid(c, 2));
                continue;
            }
            DataType v = expr(kid(c, 1));
            if (!assignable(t, v)) error(word, "case value is " + v.str() + " but 'choose' is on " + t.str());
            string value = constant(kid(c, 1));
            if (value.empty()) error(word, "case value must be a constant");
            else if (!seen.insert(value).second) error(word, "duplicate case value " + value);
            stmts(kid(c, 3));
        }
        switches--;
        table.exitBlock();
    }

    void loopStmt(const Node& n) {                               // LoopKind
        table.enterBlock();
        if (kid(n, 0).kind == "while") {
            condition(kid(n, 2), "while");
            loops++; stmts(kid(n, 4)); loops--;
        } else {
            const Node& init = kid(n, 2);
            const Node& cond = kid(n, 4);
            const Node& next = kid(n, 6);
            if (has(init) && kid(init, 0).kind == "Type") {
                DataType t = typeOf(kid(init, 0));
                assign(kid(init, 2), t, kid(init, 3));
                declare(kid(init, 1), Kind::VARIABLE, t);
            } else if (has(init)) assign(kid(init, 1), variable(kid(init, 0)), kid(init, 2));
            if (has(cond)) condition(kid(cond, 0), "for");
            if (has(next)) {
                if (kid(next, 0).kind == "ID") idEnd(kid(next, 1), variable(kid(next, 0)));
                else step(kid(next, 0), variable(kid(next, 1)));
            }
            loops++; stmts(kid(n, 8)); loops--;
        }
        table.exitBlock();
    }

    // ------------------------------------------------------------ "does every path return?"
    bool listReturns(const Node& n) const {
        for (const Node* p = &n; has(*p); p = &kid(*p, 1)) if (returns(kid(*p, 0))) return true;
        return false;
    }
    bool breaks(const Node& n) const {          // a 'break' that leaves the surrounding choose
        if (n.kind == "break") return true;
        if (n.kind == "LoopStmt" || n.kind == "SwitchStmt") return false;
        for (int k : n.kids) if (breaks(tree[k])) return true;
        return false;
    }
    bool returns(const Node& n) const {
        if (n.kind == "Stmt" || n.kind == "ElseBody") return returns(kid(n, 0));
        if (n.kind == "ReturnStmt") return true;
        if (n.kind == "Block")      return listReturns(kid(n, 1));
        if (n.kind == "TryStmt")    return returns(kid(n, 1)) && returns(kid(n, 3));
        if (n.kind == "IfStmt")     return has(kid(n, 5)) && returns(kid(n, 4)) && returns(kid(kid(n, 5), 1));
        if (n.kind == "SwitchStmt") {
            bool hasDefault = false, last = false;
            for (const Node* l = &kid(n, 5); has(*l); l = &kid(*l, 1)) {
                const Node& c = kid(*l, 0);
                if (breaks(c)) return false;
                if (kid(c, 0).kind == "default") hasDefault = true;
                last = listReturns(tree[c.kids.back()]);
            }
            return hasDefault && last;
        }
        return false;
    }

    // ------------------------------------------------------------ top level
    void structDecl(const Node& n) {
        Symbol* s = declare(kid(n, 1), Kind::STRUCT, T("struct"));
        if (s) s->type.name = s->name;
        table.enterBlock();
        for (const Node* f = &kid(n, 3); has(*f); f = &kid(*f, 3)) {
            DataType t = typeOf(kid(*f, 0));
            if (declare(kid(*f, 1), Kind::FIELD, t) && s) s->fields.push_back({kid(*f, 1).text, t});
        }
        table.exitBlock();
    }

    void param(const Node& p, vector<std::pair<const Node*, DataType>>& out) {   // Param → Type ID
        out.push_back({&kid(p, 1), typeOf(kid(p, 0))});
    }

    void function(const Node& type, const Node& tail) {
        returnType = typeOf(type);
        inMain = kid(tail, 0).kind == "mainClass";
        const Node& name = inMain ? kid(tail, 0) : kid(tail, 1);
        vector<std::pair<const Node*, DataType>> ps;
        if (!inMain && has(kid(tail, 3))) {                       // Params → Param ParamsTail
            const Node& params = kid(tail, 3);
            param(kid(params, 0), ps);
            for (const Node* r = &kid(params, 1); has(*r); r = &kid(*r, 2)) param(kid(*r, 1), ps);
        }
        if (inMain && ++mains > 1) error(name, "a program can have only one 'mainClass'");
        else {
            // declared before the body is checked, so recursion works
            Symbol* s = declare(name, Kind::FUNCTION, returnType);
            if (s) for (auto& p : ps) s->params.push_back(p.second);
        }
        table.enterBlock();                                       // parameters and body share one block
        for (auto& p : ps) declare(*p.first, Kind::PARAMETER, p.second);
        const Node& body = tree[tail.kids.back()];
        stmts(kid(body, 1));
        table.exitBlock();
        if (!inMain && returnType.base != "non" && !returns(body))
            error(name, "function '" + name.text + "' does not return a value on every path");
    }

public:
    explicit Checker(const vector<Node>& t) : tree(t) {}

    bool run() {
        const Node& program = tree[0];
        for (const Node* l = &kid(program, 1); has(*l); l = &kid(*l, 1)) {   // ItemList
            const Node& item = kid(*l, 0);
            if (kid(item, 0).kind == "StructDecl") structDecl(kid(item, 0));
            else function(kid(item, 0), kid(item, 1));
        }
        table.print();
        if (!mains) errors.push_back({tree.back().line, 1, "the program has no 'mainClass'"});
        std::stable_sort(errors.begin(), errors.end(), [](const Error& a, const Error& b) {
            return a.line != b.line ? a.line < b.line : a.col < b.col;
        });
        std::fflush(stdout);
        for (const Error& e : errors)
            std::cout << "\nSemantic error at line " << e.line << ", column " << e.col << ": " << e.msg << "\n";
        if (errors.empty()) std::cout << "\nSemantics OK: no semantic errors.\n";
        else std::cout << "\n" << errors.size() << " semantic error" << (errors.size() == 1 ? "" : "s") << " found.\n";
        return errors.empty();
    }
};

} // namespace

bool semanticCheck(const std::vector<Node>& tree) { return Checker(tree).run(); }
