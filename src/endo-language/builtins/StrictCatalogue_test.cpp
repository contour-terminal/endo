// SPDX-License-Identifier: Apache-2.0
#include <endo-language/builtins/StdlibDescriptors.hpp>

#include <CoreVM/types/TypeRegistry.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>

#include <frontend/catalogue/Catalogue.hpp>

using namespace endo;

namespace
{

/// Functions of today that are a part of the strict language and not of its catalogue.
constexpr auto LanguageNames = std::to_array<std::string_view>({ "force" });

/// Functions that today's list names, but that no code implements.
constexpr auto MissingToday = std::to_array<std::string_view>({ "File.lines" });

/// Functions of today's virtual machine that are no property of a type, though they are named like one.
constexpr auto NoProperties = std::to_array<std::string_view>(
    { "list_sort_pairs", "list_group_pairs", "path_temporary_directory", "ref_write_barrier" });

/// Whether a function is in the catalogue, or in the list of removed ones, but not in both.
[[nodiscard]] bool isAccountedFor(std::string_view name)
{
    auto const isRemoved =
        std::ranges::contains(frontend::removedFunctions(), name, &frontend::RemovedFunction::name);
    return (frontend::Catalogue::builtIn().findFunction(name) != nullptr) != isRemoved;
}

/// @return The module in which a program finds the functions of a type.
[[nodiscard]] std::string_view moduleOf(std::string_view type)
{
    return type == "FileHandle" ? "File" : type;
}

/// @return A name of the virtual machine as a program writes it: `is_readable` as `isReadable`.
[[nodiscard]] std::string inCamelCase(std::string_view name)
{
    auto result = std::string {};
    auto isUpper = false;
    for (auto const character: name)
    {
        if (character != '_')
            result += isUpper && character >= 'a' && character <= 'z'
                          ? static_cast<char>(character - 'a' + 'A')
                          : character;
        isUpper = character == '_';
    }
    return result;
}

/// @return A name in small letters.
[[nodiscard]] std::string inSmallLetters(std::string_view name)
{
    auto result = std::string { name };
    std::ranges::transform(result, result.begin(), [](char character) {
        return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
    });
    return result;
}

} // namespace

TEST_CASE("StrictCatalogue: every function of today is built in, or has a replacement", "[stdlib][strict]")
{
    for (auto const& descriptor: stdlibDescriptors())
    {
        auto const name = descriptor.userFacingName;
        if (name.empty() || std::ranges::contains(LanguageNames, name))
            continue;
        INFO(name);
        CHECK(isAccountedFor(name));
    }
}

TEST_CASE("StrictCatalogue: every function in a module of today is built in, or has a replacement",
          "[stdlib][strict]")
{
    auto const registry = CoreVM::TypeRegistry {};
    auto checked = 0;
    for (auto const& type: registry.allTypes())
        for (auto const& function: type->moduleFunctions)
        {
            auto const name = std::format("{}.{}", moduleOf(type->name), function.name);
            INFO(name);
            CHECK(isAccountedFor(name) != std::ranges::contains(MissingToday, name));
            ++checked;
        }
    CHECK(checked > 30);
}

TEST_CASE("StrictCatalogue: every property of a type of today is built in, or has a replacement",
          "[stdlib][strict]")
{
    // The code generator of today knows properties such as `mode.owner` by heart. The functions behind them
    // have no name for users, only one of the virtual machine: `filemode_owner`.
    auto const registry = CoreVM::TypeRegistry {};
    auto checked = 0;
    for (auto const& type: registry.allTypes())
        for (auto const& descriptor: stdlibDescriptors())
        {
            auto const prefix = inSmallLetters(type->name) + "_";
            // Those that make a value are functions of the module.
            if (std::ranges::contains(NoProperties, descriptor.vmName) || !descriptor.userFacingName.empty()
                || !descriptor.vmName.starts_with(prefix) || descriptor.vmName.starts_with(prefix + "from_"))
                continue;
            auto const name = inCamelCase(descriptor.vmName.substr(prefix.size()));
            INFO(type->name << '.' << name);
            CHECK((isAccountedFor(name) || isAccountedFor(std::format("{}.{}", type->name, name))));
            ++checked;
        }
    CHECK(checked >= 6);
}
