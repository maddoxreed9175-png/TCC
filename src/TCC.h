#pragma once

#include "Report.h"

#include "clang/Frontend/FrontendAction.h"
#include "clang/Tooling/Tooling.h"

// Attach to Clang's parsing and direct what gets the AST
class TCC : public clang::ASTFrontendAction {
public:
  explicit TCC(ComplexityResults &Results) : Results(Results) {}

  // Override CreateASTConsumer to send the AST to TCCASTConsumer
  std::unique_ptr<clang::ASTConsumer>
  CreateASTConsumer(clang::CompilerInstance &CI,
                     clang::StringRef File) override;

private:
  ComplexityResults &Results;
};

// Makes a TCC for each source file, all writing into the same results
class TCCActionFactory : public clang::tooling::FrontendActionFactory {
public:
  explicit TCCActionFactory(ComplexityResults &Results) : Results(Results) {}

  std::unique_ptr<clang::FrontendAction> create() override {
    return std::make_unique<TCC>(Results);
  }

private:
  ComplexityResults &Results;
};
