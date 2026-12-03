#include "ASTWalker.h"

#include "clang/Basic/SourceManager.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <cmath>
#include <sstream>

using namespace clang;

// === Complexity === //

bool Complexity::operator<(const Complexity &Other) const {
  if (expBase != Other.expBase)
    return expBase < Other.expBase;
  if (poly != Other.poly)
    return poly < Other.poly;
  return logp < Other.logp;
}

Complexity Complexity::operator*(const Complexity &Other) const {
  return {poly + Other.poly, logp + Other.logp,
          std::max(expBase, Other.expBase)};
}

std::string Complexity::str() const {
  std::ostringstream Terms;
  if (expBase > 0)
    Terms << expBase << "^n ";
  if (poly == 1)
    Terms << "n ";
  else if (poly > 0)
    Terms << "n^" << poly << " ";
  if (logp == 1)
    Terms << "log n ";
  else if (logp > 0)
    Terms << "(log n)^" << logp << " ";

  std::string Text = Terms.str();
  if (Text.empty())
    return "O(1)";
  Text.pop_back(); // trailing space
  return "O(" + Text + ")";
}

// === Helpers === //

// Calls Visit on S and on every statement nested inside it
template <typename VisitFn>
static void forEachNode(const Stmt *S, VisitFn &&Visit) {
  if (!S)
    return;
  Visit(S);
  for (const Stmt *Child : S->children())
    forEachNode(Child, Visit);
}

// The variable E is, if E is just a variable like `i`
static const VarDecl *referencedVar(const Expr *E) {
  if (const auto *Ref = dyn_cast<DeclRefExpr>(E->IgnoreParenImpCasts()))
    return dyn_cast<VarDecl>(Ref->getDecl());
  return nullptr;
}

static bool refersTo(const Stmt *S, const VarDecl *V) {
  bool Found = false;
  forEachNode(S, [&](const Stmt *Node) {
    if (const auto *Ref = dyn_cast<DeclRefExpr>(Node))
      Found |= Ref->getDecl() == V;
  });
  return Found;
}

static bool isLoop(const Stmt *S) {
  return isa<ForStmt>(S) || isa<WhileStmt>(S) || isa<DoStmt>(S) ||
         isa<CXXForRangeStmt>(S);
}

// Whether running S always leaves the function
static bool alwaysReturns(const Stmt *S) {
  if (!S)
    return false;
  if (isa<ReturnStmt>(S))
    return true;
  if (const auto *E = dyn_cast<Expr>(S))
    return isa<CXXThrowExpr>(E->IgnoreImplicit());
  if (const auto *Block = dyn_cast<CompoundStmt>(S))
    return !Block->body_empty() && alwaysReturns(Block->body_back());
  if (const auto *If = dyn_cast<IfStmt>(S))
    return alwaysReturns(If->getThen()) && alwaysReturns(If->getElse());
  return false;
}

// Standard library calls have no body here to analyze, so known ones get a
// fixed cost by name
static std::optional<Complexity> libraryCost(const FunctionDecl *Callee) {
  if (!Callee || isa<CXXMethodDecl>(Callee))
    return std::nullopt;

  static const std::set<std::string> NLogN = {"sort", "stable_sort",
                                              "partial_sort"};
  static const std::set<std::string> Linear = {
      "accumulate", "reverse", "max_element", "min_element", "fill",
      "copy",       "for_each", "find_if",    "count_if",    "unique",
      "iota",       "memset",  "memcpy",      "strlen",      "strcmp",
      "inplace_merge"};
  static const std::set<std::string> Log = {"binary_search", "lower_bound",
                                            "upper_bound"};

  std::string Name = Callee->getNameAsString();
  if (NLogN.count(Name))
    return Complexity{1, 1, 0};
  if (Linear.count(Name))
    return Complexity{1, 0, 0};
  if (Log.count(Name))
    return Complexity{0, 1, 0};
  return std::nullopt;
}

// === Traversal === //

bool ASTWalker::VisitFunctionDecl(FunctionDecl *FD) {
  // Only definitions, so recursive calls can be matched back to this FD
  if (!FD->doesThisDeclarationHaveABody() || FD->isImplicit())
    return true;

  // If function is from a header (i.e. <iostream>) skip it
  if (!Context->getSourceManager().isInMainFile(FD->getLocation()))
    return true;

  Results[FD->getNameAsString()] = traverseFunction(FD).str();

  return true; // true = keep going, don't stop the traversal
}

Complexity ASTWalker::traverse(const Stmt *S) {
  Complexity LargestNestedTc; // O(1)
  if (!S)
    return LargestNestedTc;

  if (const auto *Block = dyn_cast<CompoundStmt>(S))
    return traverseSequence(
        llvm::ArrayRef<const Stmt *>(Block->body_begin(), Block->body_end()));

  if (const auto *If = dyn_cast<IfStmt>(S))
    return traverseIf(If, [&] { return traverse(If->getElse()); });

  for (const Stmt *Child : S->children())
    LargestNestedTc = std::max(LargestNestedTc, traverse(Child));

  if (const auto *Call = dyn_cast<CallExpr>(S)) {
    if (const FunctionDecl *Callee = mainFileDefinition(Call)) {
      if (llvm::is_contained(CallStack, Callee))
        ++NumRec[Callee];
      else
        LargestNestedTc = std::max(LargestNestedTc, traverseFunction(Callee));
    } else if (std::optional<Complexity> Cost =
                   libraryCost(Call->getDirectCallee())) {
      LargestNestedTc = std::max(LargestNestedTc, *Cost);
    }
  }

  if (!isLoop(S))
    return LargestNestedTc;

  LoopFacts Facts = loopFacts(S);
  Complexity Iterations; // (cond - sval) / add is a constant when both are
  if (!Facts.sval || !Facts.cond) {
    if (Facts.exp != 0 || Facts.mult != 0)
      Iterations.logp = 1; // log((cond - sval) / add)
    else if (Facts.sqrtBound)
      Iterations.poly = 0.5; // i * i <= n stops at sqrt(n)
    else
      Iterations.poly = 1; // (cond - sval) / add
  }
  return Iterations * LargestNestedTc;
}

Complexity ASTWalker::traverseSequence(llvm::ArrayRef<const Stmt *> Stmts) {
  Complexity LargestNestedTc;
  for (size_t I = 0; I < Stmts.size(); ++I) {
    const auto *If = dyn_cast<IfStmt>(Stmts[I]);
    if (If && !If->getElse() && alwaysReturns(If->getThen())) {
      llvm::ArrayRef<const Stmt *> Rest = Stmts.drop_front(I + 1);
      return std::max(LargestNestedTc,
                      traverseIf(If, [&] { return traverseSequence(Rest); }));
    }
    LargestNestedTc = std::max(LargestNestedTc, traverse(Stmts[I]));
  }
  return LargestNestedTc;
}

Complexity ASTWalker::traverseIf(const IfStmt *If,
                                 llvm::function_ref<Complexity()> Else) {
  Complexity Header = std::max({traverse(If->getInit()),
                                traverse(If->getConditionVariableDeclStmt()),
                                traverse(If->getCond())});
  return std::max(Header, traverseExclusive(
                              {[&] { return traverse(If->getThen()); }, Else}));
}

Complexity ASTWalker::traverseExclusive(
    llvm::ArrayRef<llvm::function_ref<Complexity()>> Branches) {
  std::map<const FunctionDecl *, int> Before = NumRec;
  std::map<const FunctionDecl *, int> Merged = Before;
  Complexity LargestNestedTc;
  for (llvm::function_ref<Complexity()> Branch : Branches) {
    NumRec = Before;
    LargestNestedTc = std::max(LargestNestedTc, Branch());
    for (const auto &[Function, Count] : NumRec)
      Merged[Function] = std::max(Merged[Function], Count);
  }
  NumRec = Merged;
  return LargestNestedTc;
}

Complexity ASTWalker::traverseFunction(const FunctionDecl *FD) {
  CallStack.push_back(FD);
  NumRec[FD] = 0;
  Complexity LargestNestedTc = traverse(FD->getBody());
  CallStack.pop_back();

  int NumRecCalls = NumRec[FD];
  if (NumRecCalls == 0)
    return LargestNestedTc;

  RecursionFacts Facts = recursionFacts(FD);
  if (Facts.addrec == 0 && Facts.multrec == 0)
    note(FD, FD->getLocation(),
         "couldn't tell how the argument shrinks in the recursive call "
         "(expected n - c or n / c); assuming worst case");

  Complexity Tc;
  if (NumRecCalls == 1) {
    if (Facts.multrec != 0)
      Tc.logp = 1; // f(n / c) recurses log n deep
    else
      Tc.poly = 1; // f(n - c) recurses n deep
    return Tc * LargestNestedTc;
  }

  if (Facts.addrec != 0 || Facts.multrec == 0) {
    Tc.expBase = NumRecCalls; // numrec^n
    return Tc;
  }

  // Master theorem for T(n) = numrec * T(n / multrec) + largest_nested_tc
  double Critical = std::log(NumRecCalls) / std::log(Facts.multrec);
  if (LargestNestedTc.poly > Critical)
    return LargestNestedTc;
  Tc.poly = Critical;
  if (LargestNestedTc.poly == Critical)
    Tc.logp = LargestNestedTc.logp + 1;
  return Tc;
}

// === Loop facts === //

LoopFacts ASTWalker::loopFacts(const Stmt *Loop) {
  const Stmt *Init = nullptr;
  const Expr *Cond = nullptr;
  const Expr *Inc = nullptr;
  const Stmt *Body = nullptr;
  if (const auto *For = dyn_cast<ForStmt>(Loop)) {
    Init = For->getInit();
    Cond = For->getCond();
    Inc = For->getInc();
    Body = For->getBody();
  } else if (const auto *While = dyn_cast<WhileStmt>(Loop)) {
    Cond = While->getCond();
    Body = While->getBody();
  } else if (const auto *Do = dyn_cast<DoStmt>(Loop)) {
    Cond = Do->getCond();
    Body = Do->getBody();
  }

  // Try the variables the increment changes first, then the ones the
  // condition reads (while loops have no increment)
  std::vector<const VarDecl *> Candidates;
  auto AddCandidates = [&](const Stmt *S) {
    forEachNode(S, [&](const Stmt *Node) {
      if (const auto *Ref = dyn_cast<DeclRefExpr>(Node))
        if (const auto *V = dyn_cast<VarDecl>(Ref->getDecl()))
          if (!llvm::is_contained(Candidates, V))
            Candidates.push_back(V);
    });
  };
  AddCandidates(Inc);
  AddCandidates(Cond);

  for (const VarDecl *V : Candidates) {
    LoopFacts Facts;
    bool Updated = false;
    auto Record = [&](const Stmt *Node) {
      Updated |= recordUpdate(Node, V, Facts);
    };
    forEachNode(Inc, Record);
    forEachNode(Body, Record);
    if (!Updated)
      continue;

    Facts.sval = startValue(Init, V);
    Facts.cond = boundValue(Cond, V);
    forEachNode(Cond, [&](const Stmt *Node) {
      const auto *Mul = dyn_cast<BinaryOperator>(Node);
      if (Mul && Mul->getOpcode() == BO_Mul &&
          referencedVar(Mul->getLHS()) == V &&
          referencedVar(Mul->getRHS()) == V)
        Facts.sqrtBound = true;
    });
    return Facts;
  }

  // No tracked variable found, so it's treated as running n times
  if (!isa<CXXForRangeStmt>(Loop))
    note(Loop, Loop->getBeginLoc(),
         "couldn't identify the loop variable; assuming O(n) iterations");
  return LoopFacts();
}

bool ASTWalker::recordUpdate(const Stmt *S, const VarDecl *V,
                             LoopFacts &Facts) {
  // i++ / ++i / i-- / --i
  if (const auto *UO = dyn_cast<UnaryOperator>(S)) {
    if (!UO->isIncrementDecrementOp() || referencedVar(UO->getSubExpr()) != V)
      return false;
    ++Facts.add;
    return true;
  }

  const auto *BO = dyn_cast<BinaryOperator>(S);
  if (!BO || !BO->isAssignmentOp() || referencedVar(BO->getLHS()) != V)
    return false;
  const Expr *RHS = BO->getRHS()->IgnoreParenImpCasts();

  switch (BO->getOpcode()) {
  case BO_AddAssign:
  case BO_SubAssign:
    ++Facts.add;
    return true;
  case BO_MulAssign:
    if (referencedVar(RHS) == V) // i *= i
      ++Facts.exp;
    else
      ++Facts.mult;
    return true;
  case BO_DivAssign:
  case BO_ShlAssign:
  case BO_ShrAssign:
    ++Facts.mult;
    return true;
  case BO_Assign:
    break;
  default:
    return false;
  }

  // i = <something>
  const auto *Math = dyn_cast<BinaryOperator>(RHS);
  bool LeftIsV = Math && referencedVar(Math->getLHS()) == V;
  bool RightIsV = Math && referencedVar(Math->getRHS()) == V;
  if (LeftIsV && RightIsV && Math->getOpcode() == BO_Mul) { // i = i * i
    ++Facts.exp;
    return true;
  }
  bool UsesV = LeftIsV || RightIsV;
  // V's own initializer is skipped so `int i = n / 2; ... i = i + 1` adds
  if (divisor(RHS, {V}) != 0 ||
      (UsesV && (Math->getOpcode() == BO_Mul || Math->getOpcode() == BO_Shl))) {
    ++Facts.mult;
    return true;
  }
  if (UsesV && Math->isAdditiveOp()) {
    ++Facts.add;
    return true;
  }
  return false;
}

double ASTWalker::divisor(const Stmt *S, std::set<const VarDecl *> Followed) {
  if (!S)
    return 0;

  double Largest = 0;
  if (const auto *BO = dyn_cast<BinaryOperator>(S)) {
    std::optional<int64_t> Amount = constantValue(BO->getRHS());
    if (Amount && BO->getOpcode() == BO_Div && *Amount > 1)
      Largest = *Amount;
    else if (Amount && BO->getOpcode() == BO_Shr && *Amount > 0)
      Largest = std::pow(2, *Amount);
  }

  // Followed stops `int x = x + 1` from being followed forever
  if (const auto *Ref = dyn_cast<DeclRefExpr>(S))
    if (const auto *V = dyn_cast<VarDecl>(Ref->getDecl()))
      if (V->getInit() && Followed.insert(V).second)
        Largest = std::max(Largest, divisor(V->getInit(), Followed));

  for (const Stmt *Child : S->children())
    Largest = std::max(Largest, divisor(Child, Followed));
  return Largest;
}

std::optional<int64_t> ASTWalker::startValue(const Stmt *Init,
                                             const VarDecl *V) {
  // for (i = 0; ...) assigns instead of declaring
  if (const auto *Assign = dyn_cast_or_null<BinaryOperator>(Init))
    if (Assign->getOpcode() == BO_Assign &&
        referencedVar(Assign->getLHS()) == V)
      return constantValue(Assign->getRHS());

  if (!V->getInit())
    return std::nullopt;
  return constantValue(V->getInit());
}

std::optional<int64_t> ASTWalker::boundValue(const Expr *Cond,
                                             const VarDecl *V) {
  std::optional<int64_t> Bound;
  forEachNode(Cond, [&](const Stmt *Node) {
    const auto *Compare = dyn_cast<BinaryOperator>(Node);
    if (!Compare || !Compare->isComparisonOp())
      return;
    if (refersTo(Compare->getLHS(), V))
      Bound = constantValue(Compare->getRHS());
    else if (refersTo(Compare->getRHS(), V))
      Bound = constantValue(Compare->getLHS());
  });
  return Bound;
}

std::optional<int64_t> ASTWalker::constantValue(const Expr *E) {
  Expr::EvalResult Result;
  // Expressions in templates can depend on template arguments
  if (E->isValueDependent() || !E->EvaluateAsInt(Result, *Context))
    return std::nullopt;
  return Result.Val.getInt().getSExtValue();
}

// === Recursion facts === //

RecursionFacts ASTWalker::recursionFacts(const FunctionDecl *FD) {
  RecursionFacts Facts;
  forEachNode(FD->getBody(), [&](const Stmt *Node) {
    const auto *Call = dyn_cast<CallExpr>(Node);
    if (!Call || mainFileDefinition(Call) != FD)
      return;

    for (const Expr *Arg : Call->arguments()) {
      const auto *Math = dyn_cast<BinaryOperator>(Arg->IgnoreParenImpCasts());
      if (double Divisor = divisor(Arg); Divisor != 0)
        Facts.multrec = std::max(Facts.multrec, Divisor); // f(n / 2)
      else if (Math && Math->isAdditiveOp() &&
               (isa_and_nonnull<ParmVarDecl>(referencedVar(Math->getLHS())) ||
                isa_and_nonnull<ParmVarDecl>(referencedVar(Math->getRHS()))))
        ++Facts.addrec; // f(n - 1)
    }
  });
  return Facts;
}

const FunctionDecl *ASTWalker::mainFileDefinition(const CallExpr *Call) {
  const FunctionDecl *Callee = Call->getDirectCallee();
  const FunctionDecl *Definition = Callee ? Callee->getDefinition() : nullptr;
  if (!Definition ||
      !Context->getSourceManager().isInMainFile(Definition->getLocation()))
    return nullptr;
  return Definition;
}

void ASTWalker::note(const void *Node, SourceLocation Loc,
                     llvm::StringRef Message) {
  // Functions are traversed once per caller, so the same node comes up again
  if (!Noted.insert(Node).second)
    return;
  DiagnosticsEngine &Diags = Context->getDiagnostics();
  Diags.Report(Loc, Diags.getCustomDiagID(DiagnosticsEngine::Remark, "%0"))
      << Message;
}
