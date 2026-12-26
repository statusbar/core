#pragma once

// Copyright 2026 Jeff Koftinoff <jeff.koftinoff@statusbar.com>
// SPDX-License-Identifier: MIT

/// clang-tidy check: statusbar-condition-terms.
///
/// Reports a decision whose condition joins more than MaxTerms (default 2)
/// terms with `&&` and `||`. A decision is the condition of an `if`, of a
/// `while`, `do` or `for` loop, or of `?:`.
///
/// The reason is coverage. MC/DC asks that every term of a decision be shown
/// to change its outcome on its own. A condition written in place can be
/// given its cases only through the code around it; the same condition in a
/// function of its own, which takes the terms and returns the outcome, can
/// be given every case by a unit test. So the fix is a named function, and
/// the decision calls it:
///
///     if (locked && (age <= limit) && (!held)) {     // reported: 3 terms
///
///     if (may_follow(locked, age, limit, held)) {    // the decision
///     auto may_follow(...) -> bool                   // the tested function
///     {
///         return locked && (age <= limit) && (!held);
///     }
///
/// A `return` is no decision, so the function is not reported. There is no
/// automatic fix: the function needs a name, and its terms a meaning.
///
/// What a term is: an operand of `&&` or `||` that is neither of them, seen
/// through parentheses and `!`. `a && (b || !c)` joins three. Terms that a
/// macro in the condition expands to count like the rest: a macro is no
/// function a test can call.
///
/// Not reported:
///
///  - `if constexpr`, which the compiler decides and no test can reach both
///    ways in one build;
///  - a decision that comes whole out of a macro, `if` and all, where the
///    condition is the macro's and not the caller's;
///  - `*_test.cpp` and `*_fuzzer.cpp`, as for statusbar-block-statements.
///
/// A template is read once, as written, not once per instantiation.

#include "statusbar_tidy_discarded_status.hpp"
#include "statusbar_tidy_explicit_parentheses.hpp"

#include <clang-tidy/ClangTidyCheck.h>
#include <clang/AST/ASTTypeTraits.h>
#include <clang/AST/Expr.h>
#include <clang/AST/Stmt.h>
#include <clang/ASTMatchers/ASTMatchFinder.h>
#include <clang/ASTMatchers/ASTMatchers.h>
#include <clang/Basic/SourceManager.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/Casting.h>

namespace statusbar::tidy {

namespace condition_terms {

/// How many terms @p expr joins with `&&` and `||`, seen through parentheses
/// and `!`: 1 for an expression that is neither.
inline auto terms_of(clang::Expr const& expr) -> unsigned
{
    clang::Expr const& written = explicit_parentheses::as_written(expr);
    if (auto const* const paren = llvm::dyn_cast<clang::ParenExpr>(&written)) {
        return terms_of(*paren->getSubExpr());
    }
    auto const* const binary = llvm::dyn_cast<clang::BinaryOperator>(&written);
    if ((binary != nullptr) && binary->isLogicalOp()) {
        return terms_of(*binary->getLHS()) + terms_of(*binary->getRHS());
    }
    auto const* const unary = llvm::dyn_cast<clang::UnaryOperator>(&written);
    return ((unary != nullptr) && (unary->getOpcode() == clang::UO_LNot)) ? terms_of(*unary->getSubExpr()) : 1U;
}

/// Whether @p decision is an `if constexpr`.
inline auto is_decided_by_the_compiler(clang::Stmt const& decision) -> bool
{
    auto const* const if_stmt = llvm::dyn_cast<clang::IfStmt>(&decision);
    return (if_stmt != nullptr) && if_stmt->isConstexpr();
}

/// Whether @p decision is one the check counts the terms of: written in a
/// file, not out of a macro and not in a file of tests, and not decided by
/// the compiler.
inline auto is_counted(clang::Stmt const& decision, clang::SourceManager const& sm) -> bool
{
    clang::SourceLocation const at = decision.getBeginLoc();
    bool const written_here = at.isValid() && at.isFileID();
    return written_here && (!discarded_status::is_exempt_file(sm.getFilename(at))) && (!is_decided_by_the_compiler(decision));
}

/// Whether a match gave the check all it reads.
inline auto is_whole(clang::Stmt const* const decision, clang::Expr const* const condition, clang::SourceManager const* const sm)
    -> bool
{
    return (decision != nullptr) && (condition != nullptr) && (sm != nullptr);
}

}  // namespace condition_terms

class ConditionTermsCheck : public clang::tidy::ClangTidyCheck
{
  public:
    ConditionTermsCheck(llvm::StringRef name, clang::tidy::ClangTidyContext* context)
        : ClangTidyCheck(name, context)
        , max_terms_{Options.get("MaxTerms", 2U)}
    {}

    void storeOptions(clang::tidy::ClangTidyOptions::OptionMap& opts) override { Options.store(opts, "MaxTerms", max_terms_); }

    void registerMatchers(clang::ast_matchers::MatchFinder* finder) override
    {
        using namespace clang::ast_matchers;
        auto const condition = hasCondition(expr().bind("condition"));
        auto const decision = stmt(
            anyOf(ifStmt(condition), whileStmt(condition), doStmt(condition), forStmt(condition), conditionalOperator(condition)));
        finder->addMatcher(traverse(clang::TK_IgnoreUnlessSpelledInSource, decision.bind("decision")), this);
    }

    void check(clang::ast_matchers::MatchFinder::MatchResult const& result) override
    {
        auto const* const decision = result.Nodes.getNodeAs<clang::Stmt>("decision");
        auto const* const condition = result.Nodes.getNodeAs<clang::Expr>("condition");
        if (condition_terms::is_whole(decision, condition, result.SourceManager)) {
            look_at(*decision, condition_terms::terms_of(*condition), *result.SourceManager);
        }
    }

  private:
    /// Reports @p decision when it is one the check counts and its @p terms
    /// are more than the bound.
    void look_at(clang::Stmt const& decision, unsigned const terms, clang::SourceManager const& sm)
    {
        if ((terms > max_terms_) && condition_terms::is_counted(decision, sm)) {
            diag(
                decision.getBeginLoc(),
                "this condition joins %0 terms with && and ||; move it into a function of its own, which a unit test can "
                "give every case, and call that function here")
                << terms;
        }
    }

    unsigned max_terms_;
};

}  // namespace statusbar::tidy
