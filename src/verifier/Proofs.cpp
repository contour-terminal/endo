// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <ranges>
#include <set>
#include <utility>
#include <variant>

#include <verifier/Proofs.hpp>

namespace endo::verifier
{

namespace
{
    [[nodiscard]] std::expected<Verdict, SolverError> verdictOn(Question const& question,
                                                                Terms const& terms,
                                                                Solver& solver)
    {
        // The program never gets there.
        if (terms.isFalse(question.path))
            return Verdict { .answer = Answer::Proven, .example = {}, .reason = {} };
        if (!question.claim)
            return Verdict { .answer = Answer::Unknown,
                             .example = {},
                             .reason =
                                 question.place
                                     ? "nobody knows with which arguments it is called, or what it needs"
                                     : "the verifier does not know this operation" };
        if (terms.isTrue(*question.claim))
            return Verdict { .answer = Answer::Proven, .example = {}, .reason = {} };
        return solver.decide(terms, question);
    }

    /// @return Each `requires` that a caller can break of whom this file knows nothing.
    [[nodiscard]] std::set<typedtree::MarkId> needsOfOthers(typedtree::Tree const& tree)
    {
        auto needs = std::set<typedtree::MarkId> {};
        if (tree.kind() == typedtree::FileKind::Script)
            return needs;
        for (auto const& binding: tree.bindings())
        {
            auto const* const function = std::get_if<typedtree::Function>(&binding.definition);
            // Later lines of a session can use what is private as well.
            if (function == nullptr || (binding.isPrivate && tree.kind() == typedtree::FileKind::Module))
                continue;
            auto pending = std::vector { function->body };
            while (!pending.empty())
            {
                auto const& expr = tree.expr(pending.back());
                pending.pop_back();
                std::ranges::copy_if(
                    expr.marks, std::inserter(needs, needs.end()), [&](typedtree::MarkId mark) {
                        return tree.mark(mark).kind == typedtree::MarkKind::Requires;
                    });
                pending.append_range(expr.children);
                for (auto const& arm: typedtree::armsOf(expr))
                {
                    pending.push_back(arm.body);
                    if (arm.guard)
                        pending.push_back(*arm.guard);
                }
            }
        }
        return needs;
    }

    [[nodiscard]] typedtree::MarkState stateOfProven(typedtree::MarkId mark,
                                                     std::set<typedtree::MarkId> const& kept)
    {
        return kept.contains(mark) ? typedtree::MarkState::KeepCheck : typedtree::MarkState::Proven;
    }
} // namespace

std::expected<std::vector<Proof>, SolverError> prove(typedtree::Tree const& tree,
                                                     Modules const& modules,
                                                     Solver& solver)
{
    auto const about = questionsAbout(tree, modules);
    auto proofs = std::vector<Proof> {};
    for (auto const& question: about.questions)
    {
        auto verdict = verdictOn(question, about.terms, solver);
        if (!verdict)
            return std::unexpected(verdict.error());
        proofs.push_back({ .kind = question.kind,
                           .mark = question.mark,
                           .place = question.place,
                           .verdict = *std::move(verdict) });
    }
    return proofs;
}

bool isMistake(Proof const& proof)
{
    return (proof.verdict.answer == Answer::Proven) == (proof.kind == QuestionKind::Contradiction);
}

typedtree::ProofTable tableOf(typedtree::Tree const& tree, std::span<Proof const> proofs)
{
    auto open = std::set<typedtree::MarkId> {};
    for (auto const& proof: proofs)
        if (proof.mark && proof.kind == QuestionKind::Check && isMistake(proof))
            open.insert(*proof.mark);
    auto const kept = needsOfOthers(tree);
    auto table = typedtree::ProofTable {};
    for (auto const& proof: proofs)
        if (proof.mark && proof.kind == QuestionKind::Check && !open.contains(*proof.mark))
            table.emplace(*proof.mark, stateOfProven(*proof.mark, kept));
    return table;
}

typedtree::ProofTable tableOfProven(typedtree::Tree const& tree)
{
    auto const kept = needsOfOthers(tree);
    auto table = typedtree::ProofTable {};
    for (auto const number:
         std::views::iota(std::uint32_t { 0 }, static_cast<std::uint32_t>(tree.marks().size())))
        table.emplace(typedtree::MarkId { number }, stateOfProven(typedtree::MarkId { number }, kept));
    return table;
}

} // namespace endo::verifier
