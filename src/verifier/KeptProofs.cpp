// SPDX-License-Identifier: Apache-2.0
#include <core/Sha256.hpp>
#include <core/Utils.hpp>

#include <cstddef>
#include <format>
#include <ranges>
#include <string_view>
#include <tuple>
#include <utility>

#include <verifier/KeptProofs.hpp>
#include <verifier/SmtLib.hpp>

namespace endo::verifier
{

namespace
{
    /// How many keys a file has at most. Those of older versions of a program stay in it, so it starts anew
    /// then.
    constexpr auto MostKeys = std::size_t { 20'000 };

    /// @return The answer that is worth keeping: what makes the program run. Of a `requires`, that is a case
    /// in
    ///         which it holds; the solver has then shown that it does not contradict itself.
    [[nodiscard]] constexpr Answer lastingAnswer(QuestionKind kind)
    {
        return kind == QuestionKind::Contradiction ? Answer::Disproven : Answer::Proven;
    }

    [[nodiscard]] std::string keyOf(std::string_view identity, Terms const& terms, Question const& question)
    {
        auto hasher = core::Sha256 {};
        // The length first, so that no other two texts give the same whole.
        hasher.update(std::format("{}:{}\n{}\n",
                                  identity.size(),
                                  identity,
                                  question.kind == QuestionKind::Contradiction ? "contradiction" : "check"));
        hasher.update(toSmtLib(terms, question, SolverLimits {}));
        return core::toLowerHexString(hasher.finish());
    }
} // namespace

ProofFile::ProofFile(core::platform::FileSystem const& files, std::filesystem::path file):
    _files { &files }, _file { std::move(file) }
{
}

std::set<std::string>& ProofFile::keys()
{
    if (!_keys)
    {
        _keys.emplace();
        if (auto const text = _files->readFile(_file))
            for (auto const line: *text | std::views::split('\n'))
                if (!line.empty())
                    _keys->emplace(line.begin(), line.end());
    }
    return *_keys;
}

bool ProofFile::contains(std::string const& key)
{
    return keys().contains(key);
}

void ProofFile::add(std::string const& key)
{
    auto const isFull = keys().size() >= MostKeys;
    if (isFull)
        keys().clear();
    if (!keys().insert(key).second)
        return;
    // Behind a line break: another endo may have been ended in the middle of a line.
    auto const line = std::format("\n{}\n", key);
    std::ignore = _files->createDirectories(_file.parent_path()).and_then([&] {
        return isFull ? _files->writeFile(_file, line) : _files->appendFile(_file, line);
    });
}

KeptProofs::KeptProofs(Open open, std::string identity, std::unique_ptr<ProofStore> store):
    _open { std::move(open) }, _identity { std::move(identity) }, _store { std::move(store) }
{
}

std::expected<Verdict, SolverError> KeptProofs::decide(Terms const& terms, Question const& question)
{
    auto const key = keyOf(_identity, terms, question);
    auto const lasting = lastingAnswer(question.kind);
    if (_store->contains(key))
        return Verdict { .answer = lasting, .example = {}, .reason = {} };
    if (!_solver)
    {
        auto opened = _open();
        if (!opened)
            return std::unexpected { opened.error() };
        _solver = *std::move(opened);
    }
    auto verdict = _solver->decide(terms, question);
    if (verdict && verdict->answer == lasting)
        _store->add(key);
    return verdict;
}

} // namespace endo::verifier
