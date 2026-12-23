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
