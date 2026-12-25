// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/NotLowered.hpp>
#include <proving/Proving.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/Proofs.hpp>

namespace endo::proving
{

namespace
{
    using frontend::CheckResult;
    using frontend::Diagnostic;
    using frontend::Severity;
    using frontend::Waiting;
    using frontend::WaitingKind;
    using typedtree::SourceRange;

    /// What is said about a place whose check can fail, or could, and what helps.
    struct FailureText
    {
        typedtree::MarkKind kind {};
        std::string_view what; ///< Behind `can` or `may`.
        std::string_view hint;
    };

    constexpr auto FailureTexts = std::to_array<FailureText>({
        { .kind = typedtree::MarkKind::Overflow,
          .what = "give a number that does not fit",
          .hint = "limit the numbers, compute with 'bigint', or use a function such as 'checkedAdd'" },
        { .kind = typedtree::MarkKind::DivisionByZero,
          .what = "divide by zero",
          .hint = "look first whether the divisor is 0" },
        { .kind = typedtree::MarkKind::Index,
          .what = "be outside of the list",
          .hint = "compare the index with the length first" },
        { .kind = typedtree::MarkKind::Narrowing,
          .what = "get a number that does not fit",
          .hint = "look first whether it is in the range of the type" },
        { .kind = typedtree::MarkKind::ShiftAmount,
          .what = "shift by too many bits",
          .hint = "limit the amount first" },
        { .kind = typedtree::MarkKind::NegativeExponent,
          .what = "have a negative exponent",
          .hint = "look first whether the exponent is negative" },
        { .kind = typedtree::MarkKind::NotANumber,
          .what = "give something that is not a number",
          .hint = "look first whether the numbers are infinite, or both 0" },
        { .kind = typedtree::MarkKind::Unreachable, .what = "be reached", .hint = "handle this case" },
        { .kind = typedtree::MarkKind::Requires,
          .what = "break a 'requires' of the function",
          .hint = "look first whether its condition holds" },
        { .kind = typedtree::MarkKind::Ensures,
          .what = "be false",
          .hint = "add a 'requires' that it needs, or say less about the result" },
        { .kind = typedtree::MarkKind::Invariant,
          .what = "be false",
          .hint = "it has to hold in front of the loop, and each round has to keep it" },
        { .kind = typedtree::MarkKind::Assert,
          .what = "be false",
          .hint = "add an 'invariant' or 'requires' from which it follows" },
        { .kind = typedtree::MarkKind::Decreases,
          .what = "go on for ever",
          .hint = "the measure has to be at least 0, and smaller for the next round or call" },
        { .kind = typedtree::MarkKind::Where,
          .what = "break the condition of the type",
          .hint = "look first whether the value fulfils it, or use the function with 'try' in front of the "
                  "type" },
    });

    /// @param kind What had to be proven.
    /// @param range Where.
    /// @return The error about a place that is not proven.
    [[nodiscard]] Diagnostic errorAbout(typedtree::MarkKind kind,
                                        SourceRange const& range,
                                        verifier::Verdict const& verdict,
                                        std::string const& file)
    {
        auto const texts = std::span { FailureTexts };
        auto const& text = *std::ranges::find(texts, kind, &FailureText::kind);
        auto message = std::string {};
        if (verdict.answer == verifier::Answer::Disproven)
        {
            auto values = std::string {};
            for (auto const& each: verdict.example)
                values += std::format("{}{} = {}", values.empty() ? "" : ", ", each.name, each.value);
            message =
                std::format("this can {}{}", text.what, values.empty() ? "" : ", for example with " + values);
        }
        else
        {
            message = std::format("nothing proves that this cannot {}: {}", text.what, verdict.reason);
        }
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = file,
                 .range = range,
                 .hint = std::string { text.hint } };
    }

    /// @return An error about something that no proof is about.
    [[nodiscard]] Diagnostic errorAboutGap(CheckResult const& file,
                                           SourceRange const& range,
                                           std::string message,
                                           std::string hint = {})
    {
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = file.file,
                 .range = range,
                 .hint = std::move(hint) };
    }

    /// Adds what the proofs about a file say to its result.
    /// @return How many places are proven, and how many are an `assume` without a proof.
    [[nodiscard]] ProofCounts addProofs(CheckResult& file,
                                        std::span<verifier::Proof const> proofs,
                                        Assumptions assumptions)
    {
        auto const& tree = *file.tree;
        auto open = std::set<typedtree::MarkId> {};
        auto reported = std::set<std::pair<typedtree::MarkKind, SourceRange>> {};
        for (auto const& proof: proofs)
        {
            if (!verifier::isMistake(proof))
                continue;
            if (proof.kind == verifier::QuestionKind::Contradiction)
            {
                file.diagnostics.push_back(
                    errorAboutGap(file,
                                  tree.mark(proof.mark.value()).range,
                                  "the function can never be called: what it requires contradicts itself",
                                  "change one of the conditions"));
                continue;
            }
            if (proof.mark)
                open.insert(*proof.mark);
            // Only a `requires` can belong to another file.
            auto const kind = proof.mark ? tree.mark(*proof.mark).kind : typedtree::MarkKind::Requires;
            auto const range = proof.place ? *proof.place : tree.mark(proof.mark.value()).range;
            if (!reported.emplace(kind, range).second)
                continue;
            if (kind != typedtree::MarkKind::Assume)
                file.diagnostics.push_back(errorAbout(kind, range, proof.verdict, file.file));
            else if (assumptions == Assumptions::Refused)
                file.diagnostics.push_back(
                    errorAboutGap(file,
                                  range,
                                  "nothing proves this 'assume'",
                                  "check it with 'if' instead, and handle the case that it does not hold"));
        }
        // What has a `decreases` with a mark is proven to end, or has an error by now.
        std::erase_if(file.waiting, [&](Waiting const& each) {
            return each.measure && std::ranges::any_of(tree.marks(), [&](typedtree::Mark const& mark) {
                       return mark.kind == typedtree::MarkKind::Decreases && mark.range == *each.measure;
                   });
        });
        auto const isDuty = [](typedtree::Mark const& mark) {
            return mark.kind != typedtree::MarkKind::Known;
        };
        return { .proven =
                     static_cast<std::size_t>(std::ranges::count_if(tree.marks(), isDuty)) - open.size(),
                 .assumed = static_cast<std::size_t>(std::ranges::count_if(open, [&](typedtree::MarkId mark) {
                     return tree.mark(mark).kind == typedtree::MarkKind::Assume;
                 })) };
    }

    /// @return Where the tree of a file says that it has no checks for a clause, so that nothing can be
    ///         proven.
    [[nodiscard]] std::vector<SourceRange> uncheckedPlaces(typedtree::Tree const& tree)
    {
        auto places = std::vector<SourceRange> {};
        auto const look = [&](std::vector<typedtree::ClauseKind> const& clauses, SourceRange const& range) {
            if (!clauses.empty())
                places.push_back(range);
        };
        for (auto const& binding: tree.bindings())
            if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
                look(function->notChecked, tree.expr(function->body).range);
        for (auto const index: std::views::iota(std::uint32_t { 0 }) | std::views::take_while([&](auto id) {
                                   return tree.contains(typedtree::ExprId { id });
                               }))
            if (auto const& expr = tree.expr(typedtree::ExprId { index });
                auto const* const lambda = std::get_if<typedtree::LambdaExpr>(&expr.kind))
                look(lambda->notChecked, expr.range);
        look(tree.main().notChecked, { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 });
        return places;
    }

    /// @return Whether something that repeats is what an entry waits for.
    [[nodiscard]] bool isAbout(verifier::Repetition const& repetition, Waiting const& entry)
    {
        auto const startOf = [](SourceRange const& range) {
            return std::pair { range.line, range.column };
        };
        if (repetition.loop)
            return entry.name.empty() && startOf(*repetition.loop) == startOf(entry.range);
        return std::ranges::any_of(repetition.functions, [&](verifier::Repetition::Function const& function) {
            return function.name == entry.name && startOf(function.body) > startOf(entry.range);
        });
    }

    /// Takes away what waits for a proof that it ends, if the verifier finds out why it does.
    [[nodiscard]] std::expected<void, verifier::SolverError> findEndings(CheckResult& file,
                                                                         verifier::Modules const& modules,
                                                                         verifier::Solver& solver)
    {
        auto const isGuessed = [](Waiting const& entry) {
            return entry.kind == WaitingKind::Ending && !entry.measure;
        };
        if (!file.tree || std::ranges::none_of(file.waiting, isGuessed))
            return {};
        auto const ending =
            verifier::findEndings(*file.tree, modules, solver, [&](verifier::Repetition const& each) {
                return std::ranges::any_of(file.waiting, [&](Waiting const& entry) {
                    return isGuessed(entry) && isAbout(each, entry);
                });
            });
        if (!ending)
            return std::unexpected { ending.error() };
        // Two functions can have one name, and which one an entry means is not certain. So all have to end.
        std::erase_if(file.waiting, [&](Waiting const& entry) {
            auto const isThis = [&](verifier::Repetition const& each) {
                return isAbout(each, entry);
            };
            return isGuessed(entry) && std::ranges::any_of(ending->shown, isThis)
                   && std::ranges::none_of(ending->notShown, isThis);
        });
        return {};
    }

    /// Adds an error for whatever keeps a file from being proven as a whole.
    void addGaps(CheckResult& file)
    {
        auto gaps = std::vector<Diagnostic> {};
        auto const hasErrors =
            std::ranges::contains(file.diagnostics, Severity::Error, &Diagnostic::severity);
        if (!file.tree && !hasErrors)
            for (auto const& entry: file.notSupported)
                gaps.push_back(errorAboutGap(
                    file,
                    entry.range,
                    std::format("nothing here can be proven yet: {}",
                                std::string_view { entry.what }.substr(frontend::NotLoweredPrefix.size()))));
        if (file.tree)
            for (auto const& place: uncheckedPlaces(*file.tree))
                gaps.push_back(errorAboutGap(
                    file, place, "nothing can be proven here, since a condition is not checked yet"));
        for (auto const& entry: file.waiting)
            if (entry.kind == WaitingKind::Ending)
                gaps.push_back(errorAboutGap(
                    file,
                    entry.range,
                    entry.name.empty() ? std::format("nothing proves that this {} ends", entry.word)
                                       : std::format("nothing proves that '{}' ends", entry.name),
                    entry.measure ? "the 'decreases' has to be a whole number, or several in a tuple"
                                  : "write 'decreases' with a number that gets smaller, or: uses diverge"));
        std::erase_if(file.waiting, [](Waiting const& entry) { return entry.kind == WaitingKind::Ending; });
        std::ranges::move(gaps, std::back_inserter(file.diagnostics));
    }

    /// Adds an error for each condition that is only read.
    void addUnusedConditions(CheckResult& file)
    {
        for (auto const& entry: file.waiting)
            if (entry.kind == WaitingKind::Clause)
                file.diagnostics.push_back(errorAboutGap(
                    file,
                    entry.range,
                    std::format("this '{}' is only read so far, so nothing proves it", entry.word),
                    "write it at a parameter, a result or a variable"));
    }
} // namespace

std::expected<ProofCounts, verifier::SolverError> addProofErrors(CheckResult& file,
                                                                 verifier::Modules const& modules,
                                                                 verifier::Solver& solver,
                                                                 Assumptions assumptions)
{
    auto counts = ProofCounts {};
    if (file.tree)
    {
        auto const proofs = verifier::prove(*file.tree, modules, solver);
        if (!proofs)
            return std::unexpected { proofs.error() };
        counts = addProofs(file, *proofs, assumptions);
        counts.table = verifier::tableOf(*file.tree, *proofs);
    }
    if (auto const found = findEndings(file, modules, solver); !found)
        return std::unexpected { found.error() };
    addGaps(file);
    if (assumptions == Assumptions::Refused)
        addUnusedConditions(file);
    std::ranges::stable_sort(file.diagnostics, {}, [](Diagnostic const& each) {
        return std::tuple { each.range.line, each.range.column };
    });
    return counts;
}

std::vector<bool> needProof(std::span<ProgramFile const> files, ProofDemand demand)
{
    auto needed = files | std::views::transform([&](ProgramFile const& file) {
                      return demand == ProofDemand::WholeProgram
                             || (file.proof && file.proof->wish == frontend::syntax::ProofWish::Required);
                  })
                  | std::ranges::to<std::vector<bool>>();
    auto open = std::views::iota(std::size_t { 0 }, files.size())
                | std::views::filter([&](std::size_t index) { return needed[index]; })
                | std::ranges::to<std::vector>();
    while (!open.empty())
    {
        auto const& tree = files[open.back()].tree;
        open.pop_back();
        if (!tree)
            continue;
        for (auto const& name: tree->usedModules())
            for (auto const module: std::views::iota(std::size_t { 0 }, files.size()))
                if (!needed[module] && files[module].modules.contains(name))
                {
                    needed[module] = true;
                    open.push_back(module);
                }
    }
    // What is only the usual thing does not count against a file that says something else.
    if (demand == ProofDemand::UnlessWaived)
        for (auto const index: std::views::iota(std::size_t { 0 }, files.size()))
            if (!files[index].proof)
                needed[index] = true;
    return needed;
}

} // namespace endo::proving
