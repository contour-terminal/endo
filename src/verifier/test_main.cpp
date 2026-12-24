// SPDX-License-Identifier: Apache-2.0
#include <core/testing/SuppressWindowsDialogs.hpp>

#include <catch2/catch_session.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>

#include <verifier/SolverWorker.hpp>
#include <verifier/TestSolver.hpp>
#include <verifier/Z3Library.hpp>

namespace
{

using endo::verifier::ScriptRunner;

class EndingRunner final: public ScriptRunner
{
  public:
    [[nodiscard]] std::string identity() const override { return "ends"; }

    [[nodiscard]] std::string run(std::string const& /*script*/) override { std::_Exit(3); }
};

class SilentRunner final: public ScriptRunner
{
  public:
    [[nodiscard]] std::string identity() const override { return "is silent"; }

    [[nodiscard]] std::string run(std::string const& /*script*/) override
    {
        // Whoever started it ends it long before.
        std::this_thread::sleep_for(std::chrono::minutes { 5 });
        return {};
    }
};

/// A way in which this program can be a worker.
struct WorkerRow
{
    std::string_view option;
    endo::verifier::LoadSolver load;
};

constexpr auto Workers = std::to_array<WorkerRow>({
    { .option = endo::verifier::SolverOption, .load = endo::verifier::loadZ3 },
    { .option = endo::verifier::testing::EndingOption,
      .load = [] -> std::unique_ptr<ScriptRunner> { return std::make_unique<EndingRunner>(); } },
    { .option = endo::verifier::testing::SilentOption,
      .load = [] -> std::unique_ptr<ScriptRunner> { return std::make_unique<SilentRunner>(); } },
    { .option = endo::verifier::testing::MissingOption,
      .load = [] -> std::unique_ptr<ScriptRunner> { return nullptr; } },
});

} // namespace

int main(int argc, char const* argv[])
{
    core::testing::suppressWindowsDialogs();
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
    auto const workers = std::span { Workers };
    if (arguments.size() == 2)
        if (auto const row =
                std::ranges::find(workers, std::string_view { arguments[1] }, &WorkerRow::option);
            row != workers.end())
            return endo::verifier::serveSolver(row->load);
    return Catch::Session().run(argc, argv);
}
