// Axiom Symbol Table - a hash table with chaining, used for scoping.
//
// Every [ ] block gets its own BLOCK ID. A name is hashed to a bucket and the newest
// entry is at the END of the chain, so a lookup (searching from the end) always finds
// the innermost declaration. When a block closes, its entries leave the hash table,
// but they stay in `all` so the complete table can be printed afterwards.
#pragma once
#include <cstdio>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// A data type. base = number, dottednumber, char, flag, word, non, vector, align, pair,
// join, array, struct. Used only inside the checker: "null", "list" and "?" (already wrong).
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
        if (args.empty())     return base;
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

class SymbolTable {
    static const size_t SIZE = 101;
    std::vector<Symbol*> bucket[SIZE];
    std::deque<Symbol>   all;                       // every symbol ever declared
    std::vector<int>     open{0};                   // stack of open block IDs (0 = global)
    std::vector<int>     parent{-1};                // parent[block] = enclosing block
    std::vector<std::vector<Symbol*>> inBlock{{}};  // symbols declared in each block

    static size_t hash(const std::string& s) {
        size_t h = 0;
        for (unsigned char c : s) h = (h * 31 + c) % SIZE;
        return h;
    }

public:
    int currentBlock() const { return open.back(); }

    void enterBlock() {
        parent.push_back(open.back());
        inBlock.push_back({});
        open.push_back((int)parent.size() - 1);
    }

    void exitBlock() {
        std::vector<Symbol*>& mine = inBlock[open.back()];
        for (auto it = mine.rbegin(); it != mine.rend(); ++it) bucket[hash((*it)->name)].pop_back();
        open.pop_back();
    }

    // Innermost visible declaration of `name`, or nullptr.
    Symbol* lookup(const std::string& name) {
        std::vector<Symbol*>& chain = bucket[hash(name)];
        for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            if ((*it)->name == name) return *it;
        return nullptr;
    }

    // Adds a symbol to the current block. Returns nullptr if the block already has that name.
    Symbol* insert(Symbol s) {
        Symbol* old = lookup(s.name);
        if (old && old->block == currentBlock()) return nullptr;
        s.block = currentBlock();
        all.push_back(std::move(s));
        Symbol* p = &all.back();
        bucket[hash(p->name)].push_back(p);
        inBlock[p->block].push_back(p);
        return p;
    }

    void print() const {
        static const char* kinds[] = {"variable", "parameter", "function", "struct", "field"};
        std::printf("\nSymbol table:\n%-6s %-7s %-14s %-10s %-26s %s\n", "BLOCK", "PARENT", "NAME", "KIND", "TYPE", "LINE:COL");
        std::printf("--------------------------------------------------------------------------\n");
        for (const Symbol& s : all) {
            std::string type = s.kind == Kind::STRUCT ? "make" : s.type.str();
            if (s.kind == Kind::FUNCTION) {
                std::string p = "(";
                for (size_t i = 0; i < s.params.size(); i++) p += (i ? ", " : "") + s.params[i].str();
                type = p + ") -> " + type;
            }
            std::string par = parent[s.block] < 0 ? "-" : std::to_string(parent[s.block]);
            std::printf("%-6d %-7s %-14s %-10s %-26s %d:%d\n", s.block, par.c_str(), s.name.c_str(),
                        kinds[(int)s.kind], type.c_str(), s.line, s.col);
        }
    }
};
