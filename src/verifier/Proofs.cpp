// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <verifier/Proofs.hpp>

namespace endo::verifier
{

std::expected<std::vector<Proof>, SolverError> prove(typedtree::Tree const& tree, Solver& solver)
{
    auto const about = questionsAbout(tree);
    auto proofs = std::vector<Proof> {};
    for (auto const& question: about.questions)
    {
        if (!question.claim)
        {
            proofs.push_back({ .mark = question.mark,
                               .verdict = { .answer = Answer::Unknown,
                                            .example = {},
                                            .reason = "the verifier does not know this operation" } });
            continue;
        }
        // Nothing to ask: the program never gets there, or it holds in any case.
        if (about.terms.isFalse(question.path) || about.terms.isTrue(*question.claim))
        {
            proofs.push_back({ .mark = question.mark, .verdict = { .answer = Answer::Proven } });
            continue;
        }
        auto verdict = solver.decide(about.terms, question);
        if (!verdict)
            return std::unexpected(verdict.error());
        proofs.push_back({ .mark = question.mark, .verdict = *std::move(verdict) });
    }
    return proofs;
}

typedtree::ProofTable tableOf(std::vector<Proof> const& proofs)
{
    auto table = typedtree::ProofTable {};
    for (auto const& proof: proofs)
        if (proof.verdict.answer == Answer::Proven)
            table.emplace(proof.mark, typedtree::MarkState::Proven);
    return table;
}

} // namespace endo::verifier
