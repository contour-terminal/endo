// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/TestTree.hpp>

using Catch::Matchers::ContainsSubstring;
using endo::typedtree::BindingId;
using endo::typedtree::FileKind;
using endo::typedtree::test::TestTree;
using namespace endo::frontend;
using namespace endo::frontend::syntax;
using endo::frontend::testing::exportsOf;
using endo::frontend::testing::messages;

namespace
{

using Released = std::vector<ReleasedDefinition>;
using Names = std::vector<std::string>;

/// Whether a value of a session is made with `let` or `let mut`.
enum class Change : uint8_t
{
    Fixed,
    Mutable,
};

constexpr auto ConfigLayer = Layer { 1 };
constexpr auto OtherConfig = Layer { 2 };

/// @return What a session exports, made from the text of a module.
[[nodiscard]] ModuleInterface interfaceFrom(std::string_view session, std::string_view source)
{
    CHECK(endo::frontend::testing::typeErrorsIn(source).empty());
    return *exportsOf({ { .name = session, .source = source } }).at(std::string { session });
}

/// Sessions that define names one after the other.
struct Sessions
{
    PromptScope scope { Catalogue::builtIn() };

    /// Adds a session all of whose names count.
    Released add(std::string_view session,
                 std::string_view source,
                 SessionUses uses = {},
                 Layer layer = Layer::Prompt,
                 Change change = Change::Fixed)
    {
        auto interface = interfaceFrom(session, source);
        for (auto& [name, value]: interface.values)
            value.isMutable = change == Change::Mutable;
        auto const names = interface.values | std::views::keys | std::ranges::to<std::vector>();
        return scope.define(
            std::make_shared<ModuleInterface>(std::move(interface)), names, std::move(uses), layer);
    }

    /// @return What is reported for a line, or the types of its last definition.
    [[nodiscard]] std::string check(std::string_view source) const
    {
        auto diagnostics = Diagnostics { "" };
        auto names = resolve(syntax::parse(std::string { source }, "", diagnostics),
                             FileKind::Session,
                             Catalogue::builtIn(),
                             {},
                             diagnostics,
                             PropertyAccess::Full,
                             &scope.table());
        auto const imported = scope.exportsFor(names);
        auto const file = infer(std::move(names), Catalogue::builtIn(), imported, diagnostics);
        if (auto const all = diagnostics.all(); !all.empty())
            return messages({ all.begin(), all.end() });
        auto const& bindings = file.resolved.bindings;
        return bindings.empty() ? "" : toString(file.exports.at(bindings.back().name));
    }

    /// @return What the only name in an expression refers to.
    [[nodiscard]] std::optional<Target> targetOf(std::string_view source) const
    {
        auto diagnostics = Diagnostics { "" };
        auto const names = resolve(syntax::parse(std::string { source }, "", diagnostics),
                                   FileKind::Session,
                                   Catalogue::builtIn(),
                                   {},
                                   diagnostics,
                                   PropertyAccess::Full,
                                   &scope.table());
        return names.targets.size() == 1 ? std::optional { names.targets.begin()->second } : std::nullopt;
    }
};

/// @return What a tree holds on to that `build` fills.
template <typename Build>
[[nodiscard]] SessionUses usesIn(Build const& build)
{
    auto t = TestTree { FileKind::Session, "", "session:9" };
    build(t);
    return usesOf(t.tree);
}

/// Adds a value that outlives its command.
BindingId keptValue(TestTree& t, std::string name)
{
    return t.tree.addBinding({ .name = std::move(name),
                               .type = t.i64,
                               .generics = {},
                               .outlivesCommand = true,
                               .definition = endo::typedtree::Value {} });
}

/// Adds a function of one number that outlives its command.
BindingId keptFunction(TestTree& t, endo::typedtree::ExprId body)
{
    return t.tree.addBinding(
        { .name = "f",
          .type = t.fun({ t.i64 }, t.tree.expr(body).type),
          .generics = {},
          .outlivesCommand = true,
          .definition = endo::typedtree::Function { .params = { TestTree::param(0, t.i64) },
                                                    .body = body,
                                                    .captures = {},
                                                    .notChecked = {},
                                                    .group = {} } });
}

/// @return The value `x` of the first session.
endo::typedtree::ExprId importOfFirst(TestTree& t)
{
    return t.add(
        endo::typedtree::ImportExpr { .target = { .module = "session:1", .name = "x" }, .typeArguments = {} },
        t.i64);
}

/// @return What a session uses that holds on to `t` of the first one.
SessionUses usesFirst()
{
    return { .imports = { { .session = "session:1", .name = "t" } }, .kept = {} };
}

} // namespace

TEST_CASE("PromptScope: the newest definition counts", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let x: i64 = 1");
    CHECK(sessions.check("let a = x") == "i64");
    CHECK(sessions.check("let x = [x + 1]") == "list<i64>");
    sessions.add("session:2", "let x = \"a\"");
    CHECK(sessions.targetOf("x") == Target { ImportRef { .module = "session:2", .name = "x" } });
    CHECK(sessions.check("let a = x") == "str");
    // What the file defines itself, or in a function, comes first.
    CHECK(sessions.check("let f x = x + 1") == "i64 -> i64");
    CHECK(sessions.check("let x = 1.5\nlet a = x") == "f64");
}

TEST_CASE("PromptScope: '$NAME' behind 'let export'", "[frontend][prompt][scope][words]")
{
    auto sessions = Sessions {};
    /// @return What is reported for a line, or its tree.
    auto const typed = [&](std::string_view text) {
        auto diagnostics = Diagnostics { "" };
        auto const line = parseLine(std::string { text }, sessions.scope, diagnostics);
        if (auto const all = diagnostics.all(); !all.empty())
            return messages({ all.begin(), all.end() });
        return print(line.parts.at(0).file);
    };
    CHECK_THAT(typed("kill $UID"), ContainsSubstring("$(id -u)"));
    CHECK_THAT(typed("echo $HOME"), ContainsSubstring("(call env \"HOME\")"));
    constexpr auto IsValue = "is a value here, and no variable of the environment";

    sessions.add("session:1", "let export NAME = \"a\"\nlet export mut CHANGED = \"a\"\nlet name = \"a\"");
    CHECK(sessions.scope.meaningOf("NAME").exported == WordExport::Yes);
    CHECK_THAT(typed("echo $NAME"), ContainsSubstring("(call env \"NAME\")"));
    CHECK_THAT(typed("echo \"$NAME ${CHANGED}\""), ContainsSubstring("(call env \"CHANGED\")"));
    CHECK_THAT(typed("echo $name"), ContainsSubstring(IsValue));
    CHECK_THAT(typed("println \"$name\""), ContainsSubstring(IsValue));
    // The newest definition counts.
    sessions.add("session:2", "let NAME = \"b\"\nlet export name = \"b\"");
    CHECK_THAT(typed("echo $NAME"), ContainsSubstring(IsValue));
    CHECK_THAT(typed("echo $name"), ContainsSubstring("(call env \"name\")"));
}

TEST_CASE("PromptScope: names that only other shells have", "[frontend][prompt][scope][dropped]")
{
    auto sessions = Sessions {};
    auto const errorsOf = [&](std::string_view text) {
        auto diagnostics = Diagnostics { "" };
        std::ignore = parseLine(std::string { text }, sessions.scope, diagnostics);
        auto const all = diagnostics.all();
        return messages({ all.begin(), all.end() });
    };
    for (auto const* const text:
         { "umask 077", "alias a=b", "set -e", "type git", "ls | umask", "& umask 077" })
    {
        CAPTURE(text);
        CHECK_THAT(errorsOf(text), ContainsSubstring("is a command of other shells"));
    }
    CHECK_THAT(errorsOf("kill $UID"), ContainsSubstring("only other shells set '$UID'"));
    // A name of the user comes first.
    sessions.add("session:1", "let umask (first: str) = first");
    CHECK(errorsOf("umask \"077\"").empty());
    CHECK_THAT(errorsOf("alias a=b"), ContainsSubstring("is a command of other shells"));
}

TEST_CASE("PromptScope: layers", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let x: i64 = 1");
    sessions.add("session:2", "let x = \"a\"");
    sessions.add("session:3", "let x = 1.5", {}, ConfigLayer);
    CHECK(sessions.check("let a = x") == "f64");
    sessions.add("session:4", "let y = true");
    CHECK(sessions.scope.close(ConfigLayer) == Released { { .session = "session:3", .name = "x" } });
    CHECK(sessions.check("let a = x") == "str");
    CHECK(sessions.check("let a = y") == "bool");
    CHECK(sessions.scope.close(ConfigLayer).empty());
}

TEST_CASE("PromptScope: two configs, closed in both orders", "[frontend][prompt][scope]")
{
    for (auto const first: { ConfigLayer, OtherConfig })
    {
        auto sessions = Sessions {};
        sessions.add("session:1", "let x: i64 = 1");
        sessions.add("session:2", "let x = \"a\"", {}, ConfigLayer);
        sessions.add("session:3", "let x = 1.5", {}, OtherConfig);
        CHECK(sessions.scope.close(first).size() == 1);
        CHECK(sessions.check("let a = x") == (first == ConfigLayer ? "f64" : "str"));
        CHECK(sessions.scope.close(first == ConfigLayer ? OtherConfig : ConfigLayer).size() == 1);
        CHECK(sessions.check("let a = x") == "i64");
    }
}

TEST_CASE("PromptScope: a name that does not count", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let x: i64 = 1");
    auto const next =
        std::make_shared<ModuleInterface>(interfaceFrom("session:2", "let x = \"a\"\nlet y = 1"));
    CHECK(sessions.scope.define(next, Names { "y" }, {}, Layer::Prompt).empty());
    CHECK(sessions.check("let a = x") == "i64");
    CHECK(sessions.check("let a = y") == "i64");
}

TEST_CASE("PromptScope: assignments to earlier names", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let x = 1");
    CHECK_THAT(sessions.check("x <- 5"), ContainsSubstring("this cannot be changed"));
    CHECK_THAT(sessions.check("x <- 5"), ContainsSubstring("let mut"));
    sessions.add("session:2", "let x = 1", {}, Layer::Prompt, Change::Mutable);
    CHECK(sessions.check("x <- 5").empty());
}

TEST_CASE("PromptScope: a misspelt name", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let myFolder = \"a\"");
    CHECK_THAT(sessions.check("println myFoldr"), ContainsSubstring("myFolder"));
}

TEST_CASE("PromptScope: values, cases, types and modules hide what they replace", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "type Color = | Red | Green");
    CHECK(sessions.targetOf("Red")
          == Target { CaseRef { .type = { .module = "session:1", .name = "Color" }, .name = "Red" } });
    CHECK(sessions.add("session:2", "let Red = 1").empty());
    CHECK(sessions.targetOf("Red") == Target { ImportRef { .module = "session:2", .name = "Red" } });
    CHECK(sessions.add("session:3", "type Light = | Red | Off")
          == Released { { .session = "session:2", .name = "Red" } });
    CHECK(sessions.targetOf("Red")
          == Target { CaseRef { .type = { .module = "session:3", .name = "Light" }, .name = "Red" } });
    CHECK(sessions.targetOf("Green").has_value());

    // A type and a value can have the same name.
    sessions.add("session:4", "type point = { a: i64 }");
    sessions.add("session:5", "let point = 1");
    CHECK(sessions.check("let f (p: point) = p.a") == "point -> i64");
    CHECK(sessions.targetOf("point") == Target { ImportRef { .module = "session:5", .name = "point" } });

    sessions.add("session:6", "module Inner =\n    let a = 1\n    let b = 2");
    CHECK(sessions.check("let c = Inner.b") == "i64");
    CHECK(sessions.add("session:7", "module Inner =\n    let a = \"a\"")
          == Released { { .session = "session:6", .name = "Inner.a" },
                        { .session = "session:6", .name = "Inner.b" } });
    CHECK(sessions.check("let c = Inner.a") == "str");
    CHECK_FALSE(sessions.check("let c = Inner.b").empty());
}

TEST_CASE("PromptScope: what a name can be used for", "[frontend][prompt][scope]")
{
    struct Case
    {
        std::string_view name;
        WordKind kind;
        WordOrigin origin;
    };

    auto sessions = Sessions {};
    sessions.add("session:1",
                 "let now () = \"a\"\n"
                 "let ll (first: str) ...rest = first\n"
                 "let add = fun x -> x + 1\n"
                 "let n = 1\n"
                 "let xs = [1]\n"
                 "type Port = i64 where self > 0\n"
                 "type P = { a: i64 }\n"
                 "type Shape = | Dot | Circle of f64\n"
                 "module Inner =\n"
                 "    let f x = x + 1");
    for (auto const& [name, kind, origin]: std::vector<Case> {
             { .name = "now", .kind = WordKind::UnitFunction, .origin = WordOrigin::User },
             { .name = "ll", .kind = WordKind::VariadicFunction, .origin = WordOrigin::User },
             { .name = "add", .kind = WordKind::Function, .origin = WordOrigin::User },
             { .name = "n", .kind = WordKind::Value, .origin = WordOrigin::User },
             { .name = "xs", .kind = WordKind::List, .origin = WordOrigin::User },
             { .name = "Port", .kind = WordKind::Function, .origin = WordOrigin::User },
             { .name = "tryPort", .kind = WordKind::Function, .origin = WordOrigin::User },
             { .name = "P", .kind = WordKind::Type, .origin = WordOrigin::User },
             { .name = "Dot", .kind = WordKind::Value, .origin = WordOrigin::User },
             { .name = "Circle", .kind = WordKind::Function, .origin = WordOrigin::User },
             { .name = "Inner", .kind = WordKind::Module, .origin = WordOrigin::User },
             { .name = "Inner.f", .kind = WordKind::Function, .origin = WordOrigin::User },
             { .name = "n.a", .kind = WordKind::Unknown, .origin = WordOrigin::Nobody },
             { .name = "Inner.g", .kind = WordKind::Unknown, .origin = WordOrigin::Nobody },
             { .name = "nothing", .kind = WordKind::Unknown, .origin = WordOrigin::Nobody },
             { .name = "println", .kind = WordKind::Function, .origin = WordOrigin::Library },
             { .name = "ps", .kind = WordKind::UnitFunction, .origin = WordOrigin::Library },
             { .name = "File.readAll", .kind = WordKind::Function, .origin = WordOrigin::Library },
             { .name = "File", .kind = WordKind::Module, .origin = WordOrigin::Library },
             { .name = "Some", .kind = WordKind::Function, .origin = WordOrigin::Library },
             { .name = "None", .kind = WordKind::Value, .origin = WordOrigin::Library },
             { .name = "i64", .kind = WordKind::Function, .origin = WordOrigin::Library },
             { .name = "str", .kind = WordKind::Type, .origin = WordOrigin::Library },
         })
    {
        CAPTURE(name);
        auto const meaning = sessions.scope.meaningOf(name);
        CHECK(meaning.kind == kind);
        CHECK(meaning.origin == origin);
    }
    sessions.add("session:2", "let println x = x + 1");
    CHECK(sessions.scope.meaningOf("println").origin == WordOrigin::User);
}

TEST_CASE("PromptScope: the names in scope", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    sessions.add("session:1", "let b: i64 = 1\nlet a = \"a\"");
    sessions.add("session:2", "let b = true\ntype P = { a: i64 }", {}, ConfigLayer);
    auto const names = sessions.scope.names();
    REQUIRE(names.size() == 3);
    CHECK(names[0].name == "P");
    CHECK(names[0].kind == NameKind::Type);
    CHECK(names[0].type.empty());
    CHECK(names[1].name == "a");
    CHECK(names[1].type == "str");
    CHECK(names[1].layer == Layer::Prompt);
    CHECK(names[2].name == "b");
    CHECK(names[2].type == "bool");
    CHECK(names[2].layer == ConfigLayer);
}

TEST_CASE("PromptScope: what is released", "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    SECTION("not what a function of a later line uses")
    {
        sessions.add("session:1", "let t = 1");
        sessions.add("session:2", "let f () = 1", usesFirst());
        CHECK(sessions.add("session:3", "let t = 2").empty());
        CHECK(sessions.add("session:4", "let t = 3") == Released { { .session = "session:3", .name = "t" } });
        CHECK(sessions.add("session:5", "let f () = 2")
              == Released { { .session = "session:2", .name = "f" } });
    }
    SECTION("not what a function of the same tree uses, or a resource")
    {
        sessions.add("session:1", "let x = 1\nlet f () = x", { .imports = {}, .kept = { "x" } });
        CHECK(sessions.add("session:2", "let x = 2").empty());
        CHECK(sessions.add("session:3", "let x = 3") == Released { { .session = "session:2", .name = "x" } });
    }
    SECTION("not what a config hides, until it is hidden for good")
    {
        sessions.add("session:1", "let x = 1");
        CHECK(sessions.add("session:2", "let x = 2", {}, ConfigLayer).empty());
        CHECK(
            sessions.add("session:3", "let x = 3")
            == Released { { .session = "session:1", .name = "x" }, { .session = "session:2", .name = "x" } });
        CHECK(sessions.scope.close(ConfigLayer).empty());
    }
    SECTION("what a config defines, when it is closed, unless something uses it")
    {
        sessions.add("session:1", "let t = 1\nlet u = 1", {}, ConfigLayer);
        sessions.add("session:2", "let f () = 1", usesFirst());
        CHECK(sessions.scope.close(ConfigLayer) == Released { { .session = "session:1", .name = "u" } });
    }
    SECTION("no type")
    {
        sessions.add("session:1", "type P = { a: i64 }");
        CHECK(sessions.add("session:2", "type P = { b: i64 }").empty());
    }
    SECTION("the first of two in one tree")
    {
        auto both = interfaceFrom("session:1", "let x: i64 = 1");
        both.values.emplace("x:2", interfaceFrom("session:1", "let x = \"a\"").values.at("x"));
        auto const session = std::make_shared<ModuleInterface>(std::move(both));
        CHECK(sessions.scope.define(session, Names { "x", "x:2" }, {}, Layer::Prompt)
              == Released { { .session = "session:1", .name = "x" } });
        CHECK(sessions.targetOf("x") == Target { ImportRef { .module = "session:1", .name = "x:2" } });
        CHECK(sessions.check("let a = x") == "str");
        CHECK(sessions.add("session:2", "let x = 1")
              == Released { { .session = "session:1", .name = "x:2" } });
    }
}

TEST_CASE("PromptScope: the tenth definition in one tree is newer than the second",
          "[frontend][prompt][scope]")
{
    auto sessions = Sessions {};
    auto many = interfaceFrom("session:1", "let x = 1");
    auto const value = many.values.at("x");
    auto names = Names { "x" };
    for (auto const number: std::views::iota(2, 11))
    {
        names.push_back("x:" + std::to_string(number));
        many.values.emplace(names.back(), value);
    }
    auto const session = std::make_shared<ModuleInterface>(std::move(many));
    CHECK(sessions.scope.define(session, names, {}, Layer::Prompt).size() == 9);
    CHECK(sessions.targetOf("x") == Target { ImportRef { .module = "session:1", .name = "x:10" } });
}

TEST_CASE("PromptScope: a file sees nothing of it", "[frontend][prompt][scope]")
{
    CHECK_THAT(endo::frontend::testing::errorsIn("println x"), ContainsSubstring("unknown name 'x'"));
}

TEST_CASE("PromptScope: what a tree holds on to", "[frontend][prompt][scope]")
{
    using namespace endo::typedtree;
    auto const first = ReleasedDefinition { .session = "session:1", .name = "x" };

    // What main only showed has run.
    CHECK(usesIn([](TestTree& t) { t.main({ importOfFirst(t) }); }).imports.empty());
    // Only as long as the function is there.
    auto const inFunction = usesIn([](TestTree& t) { keptFunction(t, importOfFirst(t)); });
    CHECK(inFunction.imports.empty());
    CHECK(inFunction.byFunction.at("f") == std::set { first });
    // What a function gives can hold on to it for longer.
    CHECK(usesIn([](TestTree& t) {
              keptFunction(t, t.lambda({ TestTree::param(1, t.i64) }, importOfFirst(t)));
          }).imports
          == std::set { first });
    CHECK(usesIn([](TestTree& t) {
              t.main({ t.lambda({ TestTree::param(0, t.i64) }, importOfFirst(t)) });
          }).imports
          == std::set { first });
    CHECK(usesIn([](TestTree& t) {
              t.main({ t.add(LazyExpr {}, t.lazy(t.i64), { importOfFirst(t) }) });
          }).imports
          == std::set { first });
    CHECK(usesIn([](TestTree& t) {
              auto const element = t.add(YieldExpr {}, t.unit, { importOfFirst(t) });
              t.main({ t.add(SeqExpr {}, t.seq(t.i64), { element }) });
          }).imports
          == std::set { first });
    // The value holds on to the function.
    CHECK(usesIn([](TestTree& t) {
              t.main({ t.add(PartialExpr { .target = ImportRef { .module = "session:1", .name = "x" },
                                           .typeArguments = {} },
                             t.fun({ t.i64 }, t.i64),
                             { t.integer() }) });
          }).imports
          == std::set { first });
    // Values of modules are never released.
    CHECK(usesIn([](TestTree& t) {
              keptFunction(t, t.call(ImportRef { .module = "Text", .name = "trim" }, t.i64));
          }).imports.empty());
}

TEST_CASE("PromptScope: what a tree uses of itself", "[frontend][prompt][scope]")
{
    using namespace endo::typedtree;
    using Kept = std::set<std::string, std::less<>>;

    // `let x = 1; let x = 2; let f a = x`: the function needs the second one.
    CHECK(usesIn([](TestTree& t) {
              auto const one = keptValue(t, "x");
              auto const two = keptValue(t, "x");
              keptFunction(t, t.topLevel(two, t.i64));
              t.main({ t.init(one, t.integer()), t.init(two, t.topLevel(one, t.i64)) });
          }).byFunction.at("f")
          == std::set { ReleasedDefinition { .session = "session:9", .name = "x:2" } });
    // An assignment in a function counts as well, and so does an arm.
    CHECK(usesIn([](TestTree& t) {
              auto const x = keptValue(t, "x");
              auto const assigned = t.add(AssignExpr { TopLevelRef { x } }, t.unit, { t.integer() });
              auto const match = t.matchOf(
                  t.integer(), { { .pattern = t.any(t.i64), .guard = {}, .body = assigned } }, t.unit);
              keptFunction(t, match);
          }).byFunction.at("f")
          == std::set { ReleasedDefinition { .session = "session:9", .name = "x" } });
    // A function that calls itself can go.
    CHECK(usesIn([](TestTree& t) {
              auto const f = t.tree.nextBindingId();
              t.tree.addBinding({ .name = "f",
                                  .type = t.fun({ t.i64 }, t.i64),
                                  .generics = {},
                                  .outlivesCommand = true,
                                  .definition = Function { .params = { TestTree::param(0, t.i64) },
                                                           .body = t.call(TopLevelRef { f }, t.i64),
                                                           .captures = {},
                                                           .notChecked = {},
                                                           .group = {} } });
          }).kept.empty());
    // `let use`
    CHECK(usesIn([](TestTree& t) {
              auto const file = keptValue(t, "file");
              t.main({ t.init(file, t.integer()) },
                     { { .binding = file, .close = BuiltinRef { "File.close" } } });
          }).kept
          == Kept { "file" });
}
