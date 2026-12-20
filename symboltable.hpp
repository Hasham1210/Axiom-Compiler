// Axiom Symbol Table
//
// One chained hash table per scope (block), kept on a stack - the same idea as a
// "scope stack". Every block has a BLOCK ID (0 = global). Looking a name up starts in the
// innermost scope and moves outwards, so an inner declaration hides an outer one.
// When a block closes its hash table is dropped, but its symbols stay in `all`
// so the full table can be printed at the end.
#pragma once
#include <cstdio>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// A data type. base = number, dottednumber, char, flag, word, non, vector, align, pair,
// join, array, struct. Used only by the checker: "null", "list" and "?" (already an error).
struct DataType {
    std::string base = "?";
    std::string name;             // struct name
    std::vector<DataType> args;   // element / key / value / member types

    bool operator==(const DataType& o) const { return base == o.base && name == o.name && args == o.args; }

    std::string str() const {
        if (base == "struct") return name;
        if (base == "array")  return args[0].str() + "(array)";
        if (base == "null")   return "Null";
        if (base == "list") {
            std::string s = "(";
            for (size_t i = 0; i < args.size(); i++) s += (i ? ", " : "") + args[i].str();
            return s + ")";
        }
        if (args.empty()) return base;
        std::string s = base + "<";
        for (size_t i = 0; i < args.size(); i++) s += (i ? ", " : "") + args[i].str();
        return s + ">";
    }
};

enum class Kind { VARIABLE, PARAMETER, FUNCTION, STRUCT, FIELD };

struct Symbol {
    std::string name;
    Kind        kind;
    DataType    type;          // variable type, or return type of a function
    int         block, line, col;
    std::vector<DataType> params;                              // functions
    std::vector<std::pair<std::string, DataType>> fields;      // structs
};

// Chained hash table: hash(name) picks a bucket, collisions are kept in that bucket's list.
class HashTable {
    static const size_t SIZE = 101;
    std::vector<std::vector<Symbol*>> bucket = std::vector<std::vector<Symbol*>>(SIZE);
    static size_t hash(const std::string& s) {
        size_t h = 0;
        for (unsigned char c : s) h = (h * 31 + c) % SIZE;
        return h;
    }
public:
    Symbol* search(const std::string& name) const {
        for (Symbol* s : bucket[hash(name)]) if (s->name == name) return s;
        return nullptr;
    }
    bool insert(Symbol* s) {                       // false if the name is already in this table
        if (search(s->name)) return false;
        bucket[hash(s->name)].push_back(s);
        return true;
    }
};

class SymbolTable {
    std::deque<Symbol>    all;                     // every symbol ever declared (stable addresses)
    std::vector<HashTable> scopes{1};              // the scope stack; scopes[0] is the global scope
    std::vector<int>      open{0};                 // block IDs of the open scopes
    std::vector<int>      parent{-1};              // parent[block] = enclosing block

public:
    int currentBlock() const { return open.back(); }

    void enterScope() {
        parent.push_back(open.back());
        open.push_back((int)parent.size() - 1);
        scopes.emplace_back();
    }
    void exitScope() { scopes.pop_back(); open.pop_back(); }

    // Innermost visible declaration of `name`, or nullptr.
    Symbol* find(const std::string& name) const {
        for (size_t i = scopes.size(); i-- > 0;)
            if (Symbol* s = scopes[i].search(name)) return s;
        return nullptr;
    }

    // Adds a symbol to the current scope. Returns nullptr if the scope already has that name.
    Symbol* declare(Symbol s) {
        if (scopes.back().search(s.name)) return nullptr;
        s.block = currentBlock();
        all.push_back(std::move(s));
        scopes.back().insert(&all.back());
        return &all.back();
    }

    void print() const {
        static const char* kinds[] = {"variable", "parameter", "function", "struct", "field"};
        std::printf("\nSymbol table:\n%-6s %-7s %-14s %-10s %-30s %s\n", "BLOCK", "PARENT", "NAME", "KIND", "TYPE", "LINE:COL");
        std::printf("--------------------------------------------------------------------------------\n");
        for (const Symbol& s : all) {
            std::string type = s.kind == Kind::STRUCT ? "make" : s.type.str();
            if (s.kind == Kind::FUNCTION) {
                std::string p = "(";
                for (size_t i = 0; i < s.params.size(); i++) p += (i ? ", " : "") + s.params[i].str();
                type = p + ") -> " + type;
            }
            std::string par = parent[s.block] < 0 ? "-" : std::to_string(parent[s.block]);
            std::printf("%-6d %-7s %-14s %-10s %-30s %d:%d\n", s.block, par.c_str(), s.name.c_str(),
                        kinds[(int)s.kind], type.c_str(), s.line, s.col);
        }
    }
};
