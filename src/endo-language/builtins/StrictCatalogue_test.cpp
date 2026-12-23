// SPDX-License-Identifier: Apache-2.0
#include <endo-language/builtins/StdlibDescriptors.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string_view>

#include <frontend/catalogue/Catalogue.hpp>

using namespace endo;

namespace
{

/// Functions of today that are a part of the strict language and not of its catalogue.
constexpr auto LanguageNames = std::to_array<std::string_view>({ "force" });

} // namespace

TEST_CASE("StrictCatalogue: every function of today is built in, or has a replacement", "[stdlib][strict]")
{
    auto const& catalogue = frontend::Catalogue::builtIn();
    for (auto const& descriptor: stdlibDescriptors())
    {
        auto const name = descriptor.userFacingName;
        if (name.empty() || std::ranges::contains(LanguageNames, name))
            continue;
        INFO(name);
        auto const isRemoved =
            std::ranges::contains(frontend::removedFunctions(), name, &frontend::RemovedFunction::name);
        CHECK((catalogue.findFunction(name) != nullptr) != isRemoved);
    }
}
