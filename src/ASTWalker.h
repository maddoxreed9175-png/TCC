#pragma once

#include "Report.h"

#include "clang/AST/ASTContext.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

// A time complexity of the form expBase^n * n^poly * (log n)^logp
struct Complexity {
  double poly = 0;
  double logp = 0;
  double expBase = 0;

  // Compares growth rates, used to keep the largest nested complexity
  bool operator<(const Complexity &Other) const;
  // Multiplying complexities adds their exponents
  Complexity operator*(const Complexity &Other) const;
  // e.g. "O(n^2 log n)"
  std::string str() const;
};

// n1-n5 from pseudocode.txt, for the variable a loop is tracking
struct LoopFacts {
  std::optional<int64_t> sval; // only set when it is a constant
  std::optional<int64_t> cond; // only set when it is a constant
  int add = 0;
  int mult = 0;
  int exp = 0;
  bool sqrtBound = false; // the condition looks like i * i <= n
};

// n6-n7 from pseudocode.txt, from the arguments of recursive calls
struct RecursionFacts {
  int addrec = 0;     // how many arguments look like n - 1
  double multrec = 0; // the largest divisor in arguments like n / 2
};

class ASTWalker : public clang::RecursiveASTVisitor<ASTWalker> {
public:
  // === Constructor === //
  ASTWalker(clang::ASTContext *Context, FunctionResults &Results)
      : Context(Context), Results(Results) {}

  // **NOTE** Whenever you make a function that hooks into the parser, it
  // should return a bool so it knows whether to keep going (true) or stop
  // (false)
  // RecursiveASTVisitor calls this automatically for every FunctionDecl
  // node it walks past in the tree.
  bool VisitFunctionDecl(clang::FunctionDecl *FD);

private:
  // traverse() from pseudocode.txt: the complexity of a statement and
  // everything nested inside it
  Complexity traverse(const clang::Stmt *S);

  // traverse() for a block's statements, where `if (c) return ...;` makes
  // the statements after it its else branch
  Complexity traverseSequence(llvm::ArrayRef<const clang::Stmt *> Stmts);

  // traverse() for an if statement whose else branch is Else
  Complexity traverseIf(const clang::IfStmt *If,
                        llvm::function_ref<Complexity()> Else);

  // traverse() for branches where only one runs, so numrec counts the most
  // recursive calls in any one branch instead of the total
  Complexity
  traverseExclusive(llvm::ArrayRef<llvm::function_ref<Complexity()>> Branches);

  // traverse() for a whole function, including the recursion formulas
  Complexity traverseFunction(const clang::FunctionDecl *FD);

  // Finds the variable a loop is tracking and collects its n1-n5 values
  LoopFacts loopFacts(const clang::Stmt *Loop);

  // Counts one change to V into Facts if S is one. Returns whether it was.
  bool recordUpdate(const clang::Stmt *S, const clang::VarDecl *V,
                    LoopFacts &Facts);

  // Collects addrec and multrec from FD's calls to itself
  RecursionFacts recursionFacts(const clang::FunctionDecl *FD);

  // The largest constant S divides by (right shifts count as powers of 2),
  // or 0 if none, following variables like `mid = (low + high) / 2` back to
  // their initializers
  double divisor(const clang::Stmt *S,
                 std::set<const clang::VarDecl *> Followed = {});

  // sval: the constant the tracked variable V starts at
  std::optional<int64_t> startValue(const clang::Stmt *Init,
                                    const clang::VarDecl *V);

  // cond: the constant the loop condition compares V against
  std::optional<int64_t> boundValue(const clang::Expr *Cond,
                                    const clang::VarDecl *V);

  std::optional<int64_t> constantValue(const clang::Expr *E);

  // The called function's definition, if it is in the file being analyzed
  const clang::FunctionDecl *mainFileDefinition(const clang::CallExpr *Call);

  // Reports a remark about an assumption made for Node, once per Node
  void note(const void *Node, clang::SourceLocation Loc,
            llvm::StringRef Message);

  clang::ASTContext *Context;
  FunctionResults &Results;

  // The "visited" list from pseudocode.txt: functions currently being
  // traversed, so a call to one of them is recursive
  std::vector<const clang::FunctionDecl *> CallStack;
  // n8 = numrec for each function on the call stack
  std::map<const clang::FunctionDecl *, int> NumRec;
  // Loops and functions already given a note
  std::set<const void *> Noted;
};
