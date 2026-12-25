// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/catalogue/EmbeddedLimits.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Matchers::Equals;

namespace
{

/// Library files, and what is reported for them.
struct Mistake
{
    std::string_view prelude;
    std::string_view seq;
    std::string_view expected;
};

constexpr auto Natives = std::string_view { "val print : str -> unit\n" };

/// @return The errors in library files, each as in messages() with the file in front.
[[nodiscard]] std::string errorsIn(std::string_view prelude, std::string_view seq)
{
    auto const files = std::vector<LibraryFile> {
        { .name = "Natives.endoi", .content = std::string { Natives } },
        { .name = "Prelude.endo", .content = std::string { prelude } },
        { .name = "Seq.endo", .content = std::string { seq } },
    };
    auto const library = checkLibrary(files);
    if (library)
        return {};
    auto text = std::string {};
    for (auto const& error: library.error())
        text += std::format("{}:{}", error.file, messages({ error }));
    return text;
}

} // namespace

TEST_CASE("Library: the files that are written in Endo have no errors")
{
    auto const files = embeddedLibraryFiles();
    auto const library = checkLibrary(files);
    if (!library)
        CHECK_THAT(messages(library.error()), Equals(""));
    REQUIRE(library.has_value());
    CHECK(std::ranges::equal(
        library->files, std::array { "Prelude.endo", "Seq.endo" }, {}, &CheckedLibraryFile::name));

    // Each function has the type that its head states.
    auto count = std::ptrdiff_t { 0 };
    for (auto const& [name, file]: library->files)
    {
        auto diagnostics = Diagnostics { name };
        checkExhaustiveness(file, library->catalogue, {}, diagnostics);
        checkRules(file, library->catalogue, {}, diagnostics);
        CHECK_THAT(messages({ diagnostics.all().begin(), diagnostics.all().end() }), Equals(""));
        for (auto const& [function, type]: file.exports)
        {
            CAPTURE(name, function);
            auto const* const known = library->catalogue.findFunction(libraryNameOf(name, function));
            REQUIRE(known != nullptr);
            CHECK_THAT(toString(known->type), Equals(toString(type)));
            ++count;
        }
    }
    auto const isEndo = [](CatalogueFunction const& function) {
        return !function.isNative;
    };
    CHECK(std::ranges::count_if(library->catalogue.functions(), isEndo) == count);
}

TEST_CASE("Library: what the port relies on")
{
    auto const& library = builtInLibrary();
    for (auto const& [name, file]: library.files)
    {
        CAPTURE(name);
        // No values at the top level
        CHECK(std::ranges::all_of(file.resolved.bindings, [](ResolvedBinding const& binding) {
            return binding.kind == BindingKind::Function;
        }));
        CHECK(file.resolved.imports.empty());
        // Prelude.endo uses native functions and its own, Seq.endo also those of Prelude.endo.
        for (auto const& target: file.resolved.targets | std::views::values)
        {
            auto const* const builtin = std::get_if<BuiltinRef>(&target);
            auto const* const function =
                builtin == nullptr ? nullptr : library.catalogue.findFunction(builtin->name);
            if (function == nullptr)
                continue;
            CAPTURE(function->name);
            CHECK((function->isNative || (name == "Seq.endo" && !function->name.starts_with("Seq."))));
        }
    }
}

TEST_CASE("Library: the limits that the build has written are those of the bodies")
{
    auto const& library = builtInLibrary();
    auto const embedded = embeddedLimits();
    if (embedded.rows.empty())
        SKIP("a cross-compiled build finds the limits out itself");
    CHECK(limitsFrom(embedded) == library.limits);
    auto const types = [](Catalogue const& catalogue) {
        auto text = std::string {};
        for (auto const& function: catalogue.functions())
            text += std::format("{}: {}\n", function.name, toString(function.type));
        return text;
    };
    CHECK(types(Catalogue::builtIn()) == types(library.catalogue));

    // A function without an entry is never one without limits.
    auto limits = library.limits;
    REQUIRE(limits.erase("sort") == 1);
    auto const refused = Catalogue::load(embeddedLibraryFiles(), limits, {}, MissingLimits::Refused);
    REQUIRE_FALSE(refused.has_value());
    CHECK_THAT(refused.error().front().message, Equals("the limits of 'sort' are not known"));
}

TEST_CASE("Library: the limits follow from the bodies")
{
    /// A function, and its type with the limits.
    struct Expected
    {
        std::string_view name;
        std::string_view type;
    };

    auto const expected = GENERATE(values<Expected>({
        { "sort", "list<'a> -> list<'a> with 'a: ordered" },
        { "distinct", "list<'a> -> list<'a> with 'a: comparable" },
        { "max", "'a -> 'a -> 'a with 'a: ordered" },
        { "min", "'a -> 'a -> 'a with 'a: ordered" },
        { "abs", "'a -> 'a with 'a: number" },
        { "map", "('a -> 'b) -> list<'a> -> list<'b>" },
    }));
    CAPTURE(expected.name);
    CHECK_THAT(toString(Catalogue::builtIn().findFunction(expected.name)->type),
               Equals(std::string { expected.type }));
}

TEST_CASE("Library: a file has the limits of the files in front of it")
{
    auto const files = std::vector<LibraryFile> {
        { .name = "Natives.endoi", .content = std::string { Natives } },
        { .name = "Prelude.endo", .content = "let same (a: 'a) (b: 'a): bool = a == b" },
        { .name = "Seq.endo", .content = "let both (a: 'a) (b: 'a): bool = same a b" },
    };
    auto const library = checkLibrary(files);
    REQUIRE(library.has_value());
    auto const* const both = library->catalogue.findFunction("Seq.both");
    REQUIRE(both != nullptr);
    CHECK_THAT(toString(both->type), Equals("'a -> 'a -> bool with 'a: comparable"));
}

TEST_CASE("Library: programs keep to the limits")
{
    CHECK_THAT(lastType("let xs = sort [2; 1]"), Equals("list<i64>"));
    CHECK_THAT(typeErrorsIn("let xs = sort [fun x -> x + 1]"), !Equals(""));
    CHECK_THAT(typeErrorsIn("let xs = distinct [fun x -> x + 1]"), !Equals(""));
    CHECK_THAT(typeErrorsIn("let xs = sort [Some 1]"), !Equals(""));
    CHECK_THAT(lastType("let x = max 1.5 2.0"), Equals("f64"));
    CHECK_THAT(lastType("let s = min 5MB 6GB"), Equals("Size"));
    CHECK_THAT(lastType("let x = abs (u8 5)"), Equals("u8"));
    CHECK_THAT(typeErrorsIn("let x = max 1 2.0"), !Equals(""));
    CHECK_THAT(typeErrorsIn("let x = abs \"a\""), !Equals(""));
}

TEST_CASE("Library: mistakes in the files")
{
    auto const mistake = GENERATE(values<Mistake>({
        { "let f (x: i64): str = x",
          "",
          "Prelude.endo:1:23 expected str, got i64 -> convert it with 'toText'\n" },
        { "let same (x: 'a): 'b = x", "", "Prelude.endo:1:24 expected 'b, got 'a\n" },
        { "let f (x: i64): i64 = later x\nlet later (x: i64): i64 = x",
          "",
          "Prelude.endo:1:23 'later' is defined further down -> move its definition above this line\n" },
        { "let f (x: i64): i64 = Seq.g x",
          "let g (x: i64): i64 = x",
          "Prelude.endo:1:23 unknown module 'Seq' -> write import Seq first\n" },
        // A private function is unknown everywhere else.
        { "let private f (x: i64): i64 = x",
          "let g (x: i64): i64 = f x",
          "Seq.endo:1:23 unknown name 'f' -> to run a program, write & in front of it\n" },
    }));
    CAPTURE(mistake.prelude);
    CHECK_THAT(errorsIn(mistake.prelude, mistake.seq), Equals(std::string { mistake.expected }));
    CHECK_THAT(
        errorsIn("let private f (x: i64): i64 = x\nlet g (x: i64): i64 = f x", "let h (x: i64): i64 = g x"),
        Equals(""));
}

TEST_CASE("Library: a runtime function whose result must be closed says that it gives new values")
{
    // Without that, the checker believes that such a value belongs to somebody else, and nobody has to close
    // it.
    auto const& catalogue = builtInLibrary().catalogue;
    auto found = 0;
    for (auto const& function: catalogue.functions())
    {
        if (!function.isNative)
            continue;
        auto const& types = function.type.types;
        auto result = function.type.type;
        for ([[maybe_unused]] auto const argument: std::views::iota(uint32_t { 0 }, function.arity))
            if (auto const* const arrow = std::get_if<endo::typedtree::FunctionType>(&types[result]))
                result = arrow->result;

        // All types that the result consists of
        auto parts = std::vector { result };
        for (auto next = std::size_t { 0 }; next < parts.size(); ++next)
            parts.append_range(endo::typedtree::partsOf(types[parts[next]]));
        if (std::ranges::none_of(parts, [&](endo::typedtree::TypeId part) {
                return catalogue.ownedKinds().find(types[part]) != nullptr;
            }))
            continue;
        ++found;
        CAPTURE(function.name);
        CHECK(function.sources.hasNew);
    }
    CHECK(found > 0); // At least File.open
}
