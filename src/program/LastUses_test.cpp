// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <iterator>
#include <string>
#include <variant>
#include <vector>

#include <codegen/LastUses.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <typedtree/Tree.hpp>

using namespace endo;

/// The random functions in LastUses_test.cpp of the code generator say whether the answer is right. This says
/// that there is one for all real code of the library.
TEST_CASE("LastUses.every_function_of_the_library_is_supported")
{
    auto const trees = frontend::lowerLibrary(frontend::builtInLibrary());
    REQUIRE(trees.has_value());
    auto unsupported = std::vector<std::string> {};
    auto uses = std::size_t { 0 };
    for (auto const& tree: *trees)
        for (auto const& binding: tree.bindings())
        {
            auto const* const function = std::get_if<typedtree::Function>(&binding.definition);
            if (function == nullptr)
                continue;
            auto params = codegen::Locals {};
            std::ranges::transform(
                function->params, std::inserter(params, params.end()), &typedtree::Param::local);
            if (auto const found = codegen::findLastUses(tree, function->body, params))
                uses += found->uses.size();
            else
                unsupported.push_back(binding.name);
        }
    CHECK_THAT(unsupported, Catch::Matchers::IsEmpty());
    CHECK(uses > 100);
}
