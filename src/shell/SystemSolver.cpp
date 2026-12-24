// SPDX-License-Identifier: Apache-2.0
#include "SystemSolver.hpp"

#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <filesystem>
#include <format>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include <platform/CaptureOutput.hpp>
#include <verifier/Z3Solver.hpp>

namespace endo::check
{

namespace
{
    std::optional<std::string> runProgram(std::string const& program, std::span<std::string const> arguments)
    {
        auto output = platform::captureOutput(program, arguments, core::LiveEnvironment {});
        return output ? std::optional { std::move(output->standardOutput) } : std::nullopt;
    }

    /// @return A new folder that only this user can read, or an empty path.
    [[nodiscard]] std::filesystem::path makeFolder()
    {
        constexpr auto MostTries = 10;
        auto error = std::error_code {};
        auto const parent = std::filesystem::temp_directory_path(error);
        auto random = std::random_device {};
        for ([[maybe_unused]] auto const tries: std::views::iota(0, error ? 0 : MostTries))
        {
            auto folder = parent / std::format("endo-prove-{:08x}{:08x}", random(), random());
            // One that is there already belongs to somebody else.
            if (!std::filesystem::create_directory(folder, error) || error)
                continue;
            std::filesystem::permissions(folder, std::filesystem::perms::owner_all, error);
            return error ? std::filesystem::path {} : folder;
        }
        return {};
    }
} // namespace

std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError> openSystemSolver()
{
    auto const folder = makeFolder();
    if (folder.empty())
        return std::unexpected(verifier::SolverError::NotRun);
    auto solver = verifier::Z3Solver::open(core::LiveEnvironment {}.get("ENDO_Z3").value_or("z3"),
                                           runProgram,
                                           core::platform::NativeFileSystem::instance(),
                                           folder);
    if (!solver)
    {
        // Otherwise the folder belongs to the solver.
        auto ignored = std::error_code {};
        std::filesystem::remove(folder, ignored);
    }
    return solver;
}

} // namespace endo::check
