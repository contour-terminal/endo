// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <variant>
#include <vector>

#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/check/TreeUses.hpp>

/// The typed trees of the built-in functions that are written in Endo.
using namespace endo;
using namespace endo::frontend;
using namespace endo::frontend::testing;

TEST_CASE("Lowering: the trees of the library")
{
    auto const& library = builtInLibrary();
    auto const trees = lowerLibrary(library);
    if (!trees)
        FAIL(messages(trees.error()));
    REQUIRE(trees->size() == 2);
    CHECK(trees->front().fileName() == "Prelude.endo");
    CHECK(trees->back().fileName() == "Seq.endo");

    for (auto const& tree: *trees)
    {
        CAPTURE(tree.fileName());
        auto const mistakes = mistakesOf(tree);
        CAPTURE(mistakes);
        CHECK(mistakes.empty());
        CHECK(tree.kind() == typedtree::FileKind::Module);
        CHECK(tree.usedModules().empty());
        CHECK(tree.main().statements.empty());
        // A program sees each function with the type and the limits that it has in its own tree.
        for (auto const& binding: tree.bindings())
        {
            CAPTURE(binding.name);
            auto const* const function = std::get_if<typedtree::Function>(&binding.definition);
            REQUIRE(function != nullptr);
            CHECK(function->notChecked.empty());
            auto const* const known =
                library.catalogue.findFunction(libraryNameOf(tree.fileName(), binding.name));
            CHECK((known == nullptr) == binding.isPrivate);
            if (known == nullptr)
                continue;
            CHECK(known->arity == function->params.size());
            CHECK(known->marks.empty());
            auto generics = std::vector<typedtree::Generic> {};
            for (auto const& limits: known->type.variables)
                generics.push_back(genericFrom(limits));
            CHECK(generics == binding.generics);
        }
        // It uses native functions, and Seq.endo also those of Prelude.endo; none of its own by that name.
        for (auto const& used: tree.usedFunctions())
        {
            auto const& name = std::get<BuiltinRef>(used.target).name;
            CAPTURE(name);
            auto const* const known = library.catalogue.findFunction(name);
            REQUIRE(known != nullptr);
            auto const isOfPrelude =
                std::ranges::contains(trees->front().bindings(), name, &typedtree::Binding::name);
            CHECK((known->isNative || (isOfPrelude && tree.fileName() == "Seq.endo")));
        }
    }

    auto const prelude = typedtree::toText(trees->front());
    CHECK(prelude.contains("\"Option.map\""));
    CHECK(prelude.contains("\"FileMode.owner\""));
}

/// Writes the trees of the library, such as Prelude.tree, into the folder that the environment variable
/// ENDO_WRITE_TREES_TO names.
TEST_CASE("Lowering: write the trees of the library", "[.][write-library]")
{
    auto const* const folder = std::getenv("ENDO_WRITE_TREES_TO");
    if (folder == nullptr)
        SKIP("ENDO_WRITE_TREES_TO is not set");
    auto const trees = lowerLibrary(builtInLibrary());
    REQUIRE(trees);
    for (auto const& tree: *trees)
    {
        auto const name = std::filesystem::path { tree.fileName() }.replace_extension(".tree");
        auto file = std::ofstream { std::filesystem::path { folder } / name, std::ios::binary };
        file << typedtree::toText(tree);
        CHECK(file.good());
    }
}
