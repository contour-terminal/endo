// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <array>
#include <istream>
#include <iterator>
#include <ranges>
#include <utility>

#include <platform/WasmProgram.hpp>

namespace endo::platform
{

namespace
{
    /// What every WebAssembly file begins with.
    constexpr auto Magic = std::string_view { "\0asm", 4 };
} // namespace

bool isWebAssembly(core::platform::FileSystem const& files, std::filesystem::path const& file)
{
    auto const input = files.openRead(file);
    if (!input)
        return false;
    auto start = std::array<char, Magic.size()> {};
    (*input)->read(start.data(), std::ssize(start));
    return std::string_view { start.data(), static_cast<std::size_t>((*input)->gcount()) } == Magic;
}

std::vector<std::string> wasmRunnerArguments(std::filesystem::path const& program,
                                             EnvironmentOverlay const& variables)
{
    auto arguments = std::vector { std::string { WasmSubcommand }, std::string { WasmRunVerb } };
    for (auto const& name: variables | std::views::keys)
    {
        arguments.emplace_back(WasmEnvironmentOption);
        arguments.push_back(name);
    }
    arguments.emplace_back(EndOfWasmOptions);
    arguments.push_back(core::pathToUtf8(program));
    return arguments;
}

SpawnConfig withWasmRunner(SpawnConfig config,
                           core::platform::FileSystem const& files,
                           std::filesystem::path const& endoProgram)
{
    if (!isWebAssembly(files, config.program))
        return config;
    auto arguments = wasmRunnerArguments(config.program, config.environmentOverlay);
    arguments.append_range(std::move(config.arguments));
    config.arguments = std::move(arguments);
    config.program = endoProgram;
    return config;
}

} // namespace endo::platform
