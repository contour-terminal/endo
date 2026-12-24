// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <set>
#include <utility>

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
    auto table = typedtree::ProofTable {};
    for (auto const& proof: proofs)
    {
        if (!proof.mark || proof.kind != QuestionKind::Check || open.contains(*proof.mark))
            continue;
        auto const canBeUsedElsewhere = tree.mark(*proof.mark).kind == typedtree::MarkKind::Requires
                                        && tree.kind() != typedtree::FileKind::Script;
        table.emplace(*proof.mark,
                      canBeUsedElsewhere ? typedtree::MarkState::KeepCheck : typedtree::MarkState::Proven);
    }
    return table;
}

} // namespace endo::verifier
