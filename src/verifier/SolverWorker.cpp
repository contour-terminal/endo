// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Types.hpp>

#include <array>
#include <cstddef>
#include <cstdlib>
#include <string>

#include <platform/Streams.hpp>
#include <verifier/Messages.hpp>
#include <verifier/SolverWorker.hpp>
#include <verifier/Z3Library.hpp>

namespace endo::verifier
{

namespace
{
    /// @return Whether somebody still reads it.
    [[nodiscard]] bool answer(std::string_view text)
    {
        return platform::writeAllUnsignalled(core::platform::standardOutput(), messageOf(text))
               == platform::WriteResult::Complete;
    }
} // namespace

int serveSolver(LoadSolver load)
{
    auto const solver = load();
    if (!answer(solver ? solver->identity() : std::string {}) || !solver)
        return EXIT_FAILURE;
    auto reader = MessageReader {};
    auto bytes = std::array<char, 4096> {};
    while (!reader.isBroken())
    {
        if (auto const script = reader.next())
        {
            if (!answer(solver->run(*script)))
                return EXIT_FAILURE;
            continue;
        }
        auto const count =
            core::platform::platformRead(core::platform::standardInput(), bytes.data(), bytes.size());
        // Whoever asks has ended, or needs nothing more.
        if (count <= 0)
            return EXIT_SUCCESS;
        reader.add({ bytes.data(), static_cast<std::size_t>(count) });
    }
    return EXIT_FAILURE;
}

std::optional<int> runSolverWorker(std::span<char const* const> arguments)
{
    if (arguments.size() != 1 || std::string_view { arguments.front() } != SolverOption)
        return std::nullopt;
    return serveSolver(loadZ3);
}

} // namespace endo::verifier
