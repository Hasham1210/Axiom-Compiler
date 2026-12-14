// Static semantic analysis for Axiom: runs on the parse tree, before the program runs.
#pragma once
#include <string>
#include <vector>

// One node of the parse tree built by the predictive parser.
struct Node {
    std::string kind;        // non-terminal name (Expr, Block, ...) or terminal symbol (ID, chk, ...)
    std::string text;        // lexeme (terminals only)
    int line, col;
    std::vector<int> kids;   // indexes of the children, left to right
};

// tree[0] is Program. Prints the symbol table and errors; returns true if there are no errors.
bool semanticCheck(const std::vector<Node>& tree);
