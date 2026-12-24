// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectScheme.hpp>

using namespace endo::frontend;
using endo::typedtree::Effect;

namespace
{

/// The effects that a declaration has to give.
struct Expected
{
    std::string_view type;             ///< What stands behind `val f : `.
    std::vector<LatentEffects> arrows; ///< Its entries.
};

/// Loads a file with a single function or value `f`.
[[nodiscard]] CatalogueFunction load(std::string file, std::string content)
{
    auto const catalogue = Catalogue::load(
        std::vector<LibraryFile> { { .name = std::move(file), .content = std::move(content) } });
    INFO((catalogue ? std::string {} : catalogue.error().front().message));
    REQUIRE(catalogue.has_value());
    auto const* const function = catalogue->findFunction("f");
    REQUIRE(function != nullptr);
    return *function;
}

[[nodiscard]] CatalogueFunction native(std::string_view type)
{
    // Any function can say what it keeps, and one that takes another one has to. A list is no function.
    auto const isFunction = type.contains("->") && !(type.starts_with("list<(") && type.ends_with(")>"));
    return load("N.endoi", std::format("val f : {}{}", type, isFunction ? " keeps nothing" : ""));
}

constexpr auto None = endo::typedtree::EffectSet {};

} // namespace

TEST_CASE("EffectScheme: the effects of a declaration, there and back", "[frontend][effects]")
{
    auto const expectations = std::vector<Expected> {
        { .type = "i64", .arrows = {} },
        { .type = "str -> str -> unit uses env",
          .arrows = { {}, { .own = { Effect::Env }, .ofParameters = {} } } },
        { .type = "(unit -> 'a) -> i64 uses clock",
          .arrows = { { .own = { Effect::Clock }, .ofParameters = { 0 } },
                      { .own = None, .ofParameters = { 0 } } } },
        { .type = "i64 -> (str -> str) -> i64 uses net",
          .arrows = { {},
                      { .own = { Effect::Net }, .ofParameters = { 1 } },
                      { .own = None, .ofParameters = { 1 } } } },
        { .type = "(str -> str uses none) -> unit", .arrows = { {}, {} } },
        { .type = "(str -> str uses net) -> unit",
          .arrows = { {}, { .own = { Effect::Net }, .ofParameters = {} } } },
        { .type = "list<(unit -> unit)> -> unit", .arrows = { {}, {} } },
        { .type = "list<(unit -> unit uses console, net)> -> unit",
          .arrows = { {}, { .own = { Effect::Console, Effect::Net }, .ofParameters = {} } } },
        { .type = "((i64 -> i64 uses net, clock), i64) -> unit",
          .arrows = { {}, { .own = { Effect::Net, Effect::Clock }, .ofParameters = {} } } },
        // A parameter of a parameter.
        { .type = "((i64 -> i64) -> i64) -> unit",
          .arrows = { { .own = None, .ofParameters = { 0 } }, { .own = None, .ofParameters = { 0 } }, {} } },
        // All arrows of a type that is no definition.
        { .type = "('a -> 'b -> 'a) -> list<'b> -> 'a",
          .arrows = { {},
                      { .own = None, .ofParameters = { 0 } },
                      { .own = None, .ofParameters = { 0 } },
                      { .own = None, .ofParameters = { 0 } } } },
        { .type = "list<(i64 -> i64 -> i64 uses net)>",
          .arrows = { { .own = { Effect::Net }, .ofParameters = {} },
                      { .own = { Effect::Net }, .ofParameters = {} } } },
        // What a function returns.
        { .type = "i64 -> (i64 -> i64 uses net) uses clock",
          .arrows = { { .own = { Effect::Clock }, .ofParameters = {} },
                      { .own = { Effect::Net }, .ofParameters = {} } } },
        { .type = "i64 -> (i64 -> i64) uses clock",
          .arrows = { { .own = { Effect::Clock }, .ofParameters = {} }, {} } },
        // Parts of a parameter with effects of their own.
        { .type = "(i64 -> (i64 -> i64 uses net)) -> unit",
          .arrows = { { .own = None, .ofParameters = { 0 } },
                      { .own = None, .ofParameters = { 0 } },
                      { .own = { Effect::Net }, .ofParameters = {} } } },
        { .type = "(i64 -> (i64 -> i64) uses net) -> unit",
          .arrows = { {}, { .own = { Effect::Net }, .ofParameters = {} }, {} } },
        { .type = "(i64 -> (i64 -> i64 uses net) uses none) -> unit",
          .arrows = { {}, {}, { .own = { Effect::Net }, .ofParameters = {} } } },
    };
    for (auto const& [type, arrows]: expectations)
    {
        INFO(type);
        auto const function = native(type);
        CHECK(function.effects.arrows == arrows);
        CHECK(function.effects.arrows.size() == countArrows(function.type.types, function.type.type));
        CHECK(toString(function.type, function.effects) == type);
    }
}

TEST_CASE("EffectScheme: parentheses around a result change nothing", "[frontend][effects]")
{
    CHECK(native("(i64 -> (i64 -> i64)) -> unit").effects == native("(i64 -> i64 -> i64) -> unit").effects);
}

TEST_CASE("EffectScheme: the head of a function in Endo gives its effects", "[frontend][effects]")
{
    auto const f = load("Prelude.endo",
                        "let f () (run: str -> unit) (only: unit -> unit uses net): unit\n"
                        "    uses diverge\n"
                        "  = ()\n");
    CHECK(f.effects.arrows
          == std::vector<LatentEffects> {
              {}, {}, { None, { 1 } }, { { Effect::Diverge }, { 1 } }, { { Effect::Net }, {} } });
    CHECK(toString(f.type, f.effects)
          == "unit -> (str -> unit) -> (unit -> unit uses net) -> unit uses diverge");
    CHECK(toString(f.type, f.effects, std::vector<std::string> { "", "run", "only" })
          == "unit -> (run: str -> unit) -> (only: unit -> unit uses net) -> unit uses diverge");
}

TEST_CASE("EffectScheme: names of parameters", "[frontend][effects]")
{
    auto const read = native("str -> result<i64, str> uses fs.read");
    CHECK(toString(read.type, read.effects, std::vector<std::string> { "path" })
          == "(path: str) -> result<i64, str> uses fs.read");
    // They tell what is a result.
    auto const later = native("str -> str -> i64 uses net");
    CHECK(toString(later.type, later.effects, std::vector<std::string> { "path" })
          == "(path: str) -> (str -> i64 uses net)");
}

TEST_CASE("EffectScheme: limits stand behind the effects", "[frontend][effects]")
{
    auto const f = load("N.endoi", "val f<'a: number> : 'a -> unit uses console");
    CHECK(toString(f.type, f.effects) == "'a -> unit uses console with 'a: number");
    CHECK(toString(f.type) == "'a -> unit with 'a: number");
}

TEST_CASE("EffectScheme: what an argument does", "[frontend][effects]")
{
    auto const f = native("(unit -> unit) -> list<(unit -> unit)> -> i64 uses net");
    CHECK(effectsAtArgument(f.type, f.effects, 1) == LatentEffects {});
    CHECK(effectsAtArgument(f.type, f.effects, 2)
          == LatentEffects { .own = { Effect::Net }, .ofParameters = { 0 } });
    // A missing entry is not known.
    CHECK(effectsAtArgument(f.type, {}, 2).own == NotKnownEffects);
}
