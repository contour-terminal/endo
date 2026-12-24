// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SettingsOfShell.hpp>
#include <shell/engine/TestSurroundings.hpp>
#include <shell/ui/PromptConfig.hpp>
#include <shell/ui/PromptPresets.hpp>

#include <core/tui/Terminal.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <runtime/ShellProperties.hpp>
#include <typedtree/Tree.hpp>

using namespace endo;
using namespace endo::engine;
using namespace endo::engine::testing;
using core::tui::ColorScheme;
using runtime::PropertyCase;
using runtime::PropertyChange;
using runtime::PropertyValue;

namespace
{

/// The names of the cases of a built-in union.
std::vector<std::string> casesOf(std::string_view type)
{
    auto const* const known = frontend::Catalogue::builtIn().findType(type);
    REQUIRE(known != nullptr);
    REQUIRE(known->declaration != nullptr);
    return frontend::describe(*known->declaration).cases;
}

/// `endo-signature` as the name of a case, `EndoSignature`.
std::string asCase(std::string_view name)
{
    auto result = std::string {};
    auto isStart = true;
    for (auto const letter: name)
    {
        if (letter != '-')
            result += static_cast<char>(isStart ? letter - 'a' + 'A' : letter);
        isStart = letter == '-';
    }
    return result;
}

/// How the front end calls the use of a property.
frontend::PropertyForm formOf(PropertyUse use)
{
    switch (use)
    {
        case PropertyUse::Plain: return frontend::PropertyForm::Plain;
        case PropertyUse::Function: return frontend::PropertyForm::Function;
        case PropertyUse::ReadOnly: return frontend::PropertyForm::ReadOnly;
    }
    return {};
}

/// Settings of a dark terminal.
SettingsOfShell darkSettings()
{
    return SettingsOfShell { ColorScheme::Dark, true };
}

/// Keeps the texts it is to show.
class KeptTexts final: public PromptMessages
{
  public:
    void show(frontend::Diagnostic const& diagnostic, std::string_view /*source*/) override
    {
        all.push_back(diagnostic.message);
    }

    void show(std::string_view text) override { all.emplace_back(text); }

    std::vector<std::string> all;
};

/// A prompt whose programs set properties.
struct PropertyPrompt
{
    TestSurroundings around;
    SettingsOfShell settings { ColorScheme::Dark, true };
    Engine engine = [this] {
        auto surroundings = around.get();
        surroundings.properties = &settings;
        return Engine::create(surroundings).value();
    }();
    KeptTexts messages;
    /// So long that a function which ends does so also on a busy machine.
    static constexpr auto Budget = std::chrono::milliseconds { 1000 };
    PropertyFunctions functions { engine, messages, Budget };
    int lines = 0;

    /// Runs statements that can use `Prompt.set` and `Prompt.setFunction`.
    Outcome run(std::string statements, frontend::Layer layer = frontend::Layer::Prompt)
    {
        return engine.run(sessionTree({ .name = std::format("line-{}", ++lines),
                                        .uses = R"((builtin "Prompt.set" (type 26) (arity 2) (generics ()))
                                     (builtin "Prompt.setFunction" (type 22) (arity 2) (generics)))",
                                        .statements = std::move(statements) }),
                          {},
                          layer);
    }

    /// Sets the preset `LambdaClean`.
    Outcome setPreset(frontend::Layer layer = frontend::Layer::Prompt)
    {
        auto const tree = treeOf(std::format(R"((tree 4 "" session "session:preset-{0}"
  (types (0 unit) (1 str) (2 (named "session:preset-{0}" "Preset")) (3 (var 0)) (4 (fun 3 0)) (5 (fun 1 4)))
  (uses (builtin "Prompt.set" (type 5) (arity 2) (generics ())))
  (union "session:preset-{0}" "Preset" 0 (case "MinimalArrow") (case "LambdaClean"))
  (main (notChecked) (cleanup)
    (callDirect (builtin "Prompt.set") 0 @1:1-1:9 (typeArgs 2)
      (string "Prompt.preset" 1 @1:1-1:9) (case "LambdaClean" 2 @1:1-1:9)))))",
                                             ++lines));
        return engine.run(tree, {}, layer);
    }

    /// Sets a property to a function.
    /// @param text What it returns.
    /// @param before What it does before that.
    Outcome setFunction(std::string_view name, std::string_view text, std::string_view before = {})
    {
        return run(std::format(
            R"((callDirect (builtin "Prompt.setFunction") 0 @1:1-1:9 (typeArgs) (string "{}" 2 @1:1-1:9)
  (lambda 20 @1:1-1:9 (params (0 "" 0)) (captures) (notChecked)
    (block 2 @1:1-1:9 (cleanup) {} (string "{}" 2 @1:1-1:9)))))",
            name,
            before,
            text));
    }

    Outcome setIndicator(std::string_view text, std::string_view before = {})
    {
        return setFunction("Prompt.indicator", text, before);
    }

    /// The indicator of a new prompt.
    std::optional<std::string> indicator()
    {
        functions.startPrompt();
        return functions.value("Prompt.indicator");
    }
};

} // namespace

TEST_CASE("SettingsOfShell.the_table_is_that_of_the_front_end")
{
    auto const ours = describeProperties();
    REQUIRE(ours.size() == frontend::ShellProperties.size());
    for (auto const& theirs: frontend::ShellProperties)
    {
        CAPTURE(theirs.name);
        auto const own = std::ranges::find(ours, theirs.name, &PropertyDescription::name);
        REQUIRE(own != ours.end());
        CHECK(own->type == theirs.type);
        CHECK(formOf(own->use) == theirs.form);
    }
}

TEST_CASE("SettingsOfShell.the_cases_are_those_of_the_front_end")
{
    auto settings = darkSettings();
    auto const& prompt = settings.settings().prompt;

    auto const presets = casesOf("Prompt.Preset");
    CHECK(presets.size() == promptPresetNames().size());
    for (auto number = uint32_t { 0 }; auto const& name: presets)
    {
        CHECK(settings.set("Prompt.preset", PropertyCase { number }) == PropertyChange::MadeWithoutFunctions);
        CHECK(asCase(prompt.name) == name);
        CHECK(settings.get("Prompt.preset") == PropertyValue { PropertyCase { number } });
        ++number;
    }

    auto const check = [&]<typename Value>(std::string_view property,
                                           std::string_view type,
                                           Value PromptConfig::* member,
                                           std::vector<std::pair<std::string, Value>> const& expected) {
        CAPTURE(property);
        auto const cases = casesOf(type);
        REQUIRE(cases.size() == expected.size());
        for (auto number = uint32_t { 0 }; auto const& [name, value]: expected)
        {
            CHECK(cases[number] == name);
            CHECK(settings.set(property, PropertyCase { number }) == PropertyChange::Made);
            CHECK(prompt.*member == value);
            CHECK(settings.get(property) == PropertyValue { PropertyCase { number } });
            ++number;
        }
        CHECK(settings.set(property, PropertyCase { static_cast<uint32_t>(cases.size()) })
              == PropertyChange::Refused);
    };
    check("Prompt.layout",
          "Prompt.Layout",
          &PromptConfig::layout,
          { { "SingleLine", PromptLayoutKind::SingleLine },
            { "TwoLine", PromptLayoutKind::TwoLine },
            { "Boxed", PromptLayoutKind::Boxed },
            { "Powerline", PromptLayoutKind::Powerline } });
    check("Prompt.separator",
          "Prompt.Separator",
          &PromptConfig::separator,
          { { "Hidden", SeparatorStyle::None },
            { "Bar", SeparatorStyle::Bar },
            { "Powerline", SeparatorStyle::Powerline },
            { "Rounded", SeparatorStyle::Rounded },
            { "Boxed", SeparatorStyle::Boxed } });
    check("Prompt.transient",
          "Prompt.Transient",
          &PromptConfig::transient,
          { { "Off", TransientMode::Off },
            { "Minimal", TransientMode::Minimal },
            { "Arrow", TransientMode::Arrow } });
}

TEST_CASE("SettingsOfShell.values")
{
    // The last value is what reading it gives then.
    using Row = std::tuple<std::string_view, PropertyValue, PropertyValue>;
    auto settings = darkSettings();
    for (auto const& [name, value, expected]: std::vector<Row> {
             { "Prompt.spacing", int64_t { 0 }, int64_t { 0 } },
             { "Prompt.spacing", int64_t { 7 }, int64_t { 1 } },
             { "Prompt.spacing", int64_t { -7 }, int64_t { 0 } },
             { "Prompt.durationThreshold", int64_t { 5000 }, int64_t { 5000 } },
             { "Shell.exitConfirmTimeout", int64_t { -1 }, int64_t { 0 } },
             { "Shell.lsIcons", false, false },
             { "Shell.lsDirectorySlash", false, false },
             { "Shell.hyperlinks", false, false },
             { "Shell.integration", false, false },
             { "Prompt.colorBackground", "#1a1b26", "#1A1B26" },
             { "Prompt.colorBackground", "blue", "#1A1B26" },
             { "Prompt.colorBackground", "#000000:#ffffff", "#1A1B26" },
             { "Prompt.colorBackground", "transparent", "transparent" },
             { "Prompt.colorBackground", "theme", "theme" },
         })
    {
        CAPTURE(name);
        CHECK(settings.set(name, value) == PropertyChange::Made);
        CHECK(settings.get(name) == expected);
    }
    CHECK(settings.get("Shell.isInteractive") == PropertyValue { true });
}

TEST_CASE("SettingsOfShell.what_is_refused")
{
    auto settings = darkSettings();
    CHECK(settings.takeChange());
    for (auto const& [name, value]: std::vector<std::pair<std::string_view, PropertyValue>> {
             { "Prompt.spacing", true },
             { "Prompt.spacing", "1" },
             { "Prompt.layout", int64_t { 1 } },
             { "Prompt.preset", PropertyCase { 10 } },
             { "Shell.lsIcons", int64_t { 1 } },
             { "Prompt.colorBackground", PropertyCase { 0 } },
             { "Shell.isInteractive", false },
             { "Prompt.indicator", "> " },
             { "Prompt.colour", "blue" },
         })
    {
        CAPTURE(name);
        CHECK(settings.set(name, value) == PropertyChange::Refused);
    }
    CHECK_FALSE(settings.takeChange());
    CHECK(settings.get("Prompt.indicator") == std::nullopt);
    CHECK(settings.get("Prompt.colour") == std::nullopt);
}

TEST_CASE("SettingsOfShell.a_preset_resets_the_prompt")
{
    auto settings = darkSettings();
    CHECK(settings.settings().prompt.name == "endo-signature");
    CHECK(settings.get("Prompt.colorBackground") == PropertyValue { "transparent" });

    REQUIRE(settings.set("Prompt.spacing", int64_t { 0 }) == PropertyChange::Made);
    REQUIRE(settings.set("Shell.exitConfirmTimeout", int64_t { 5 }) == PropertyChange::Made);
    REQUIRE(settings.set("Shell.lsIcons", false) == PropertyChange::Made);
    CHECK(settings.takeChange());
    REQUIRE(settings.set("Prompt.preset", PropertyCase { 2 }) == PropertyChange::MadeWithoutFunctions);
    CHECK(settings.takeChange());
    CHECK_FALSE(settings.takeChange());
    CHECK(settings.get("Prompt.spacing") == PropertyValue { int64_t { 1 } });
    CHECK(settings.get("Shell.exitConfirmTimeout") == PropertyValue { int64_t { 1000 } });
    CHECK(settings.get("Prompt.colorBackground") == PropertyValue { "theme" });
    // This is no property of the prompt.
    CHECK(settings.get("Shell.lsIcons") == PropertyValue { false });
}

TEST_CASE("SettingsOfShell.a_terminal_becomes_light")
{
    auto settings = darkSettings();
    REQUIRE(settings.set("Prompt.layout", PropertyCase { 0 }) == PropertyChange::Made);
    REQUIRE(settings.set("Prompt.colorBackground", "#102030") == PropertyChange::Made);
    settings.setColorScheme(ColorScheme::Light);
    auto const light = promptPreset("endo-signature", ColorScheme::Light);
    auto const& prompt = settings.settings().prompt;
    CHECK(prompt.auroraBackground == light.auroraBackground);
    REQUIRE(prompt.colorOverrides.path.has_value());
    CHECK(prompt.colorOverrides.path->colors == light.colorOverrides.path->colors);
    // What the user has set stays.
    CHECK(prompt.layout == PromptLayoutKind::SingleLine);
    CHECK(settings.get("Prompt.colorBackground") == PropertyValue { "#102030" });
}

TEST_CASE("PropertyFunctions.values")
{
    auto prompt = PropertyPrompt {};
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(prompt.setIndicator("> ").kind == Outcome::Kind::Completed);
    CHECK(prompt.indicator() == "> ");
    // The prompt asks for it by the name that the settings give.
    CHECK(prompt.settings.settings().prompt.indicatorFn == "Prompt.indicator");
    CHECK(prompt.setIndicator("").kind == Outcome::Kind::Completed);
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(prompt.messages.all.empty());

    // Another property leaves it alone, and a preset resets it.
    CHECK(prompt.setIndicator("> ").kind == Outcome::Kind::Completed);
    CHECK(prompt
              .run(R"((callDirect (builtin "Prompt.set") 0 @1:1-1:9 (typeArgs 1)
                      (string "Prompt.spacing" 2 @1:1-1:9) (int 0 1 @1:1-1:9)))")
              .kind
          == Outcome::Kind::Completed);
    CHECK(prompt.settings.get("Prompt.spacing") == PropertyValue { int64_t { 0 } });
    CHECK(prompt.indicator() == "> ");
    CHECK(prompt.setPreset().kind == Outcome::Kind::Completed);
    CHECK(prompt.settings.settings().prompt.name == "lambda-clean");
    CHECK(prompt.indicator() == std::nullopt);
}

TEST_CASE("SettingsOfShell.a_config_is_left")
{
    auto prompt = PropertyPrompt {};
    auto& settings = prompt.settings;
    constexpr auto Config = frontend::Layer { 1 };
    auto const valuesNow = [&] {
        auto values = std::vector<std::optional<PropertyValue>> {};
        for (auto const name: settings.names())
            values.push_back(settings.get(name));
        return values;
    };
    REQUIRE(settings.set("Prompt.spacing", int64_t { 0 }) == PropertyChange::Made);
    REQUIRE(settings.set("Prompt.colorBackground", "#102030") == PropertyChange::Made);
    REQUIRE(settings.set("Shell.lsIcons", false) == PropertyChange::Made);
    CHECK(prompt.setIndicator("> ").kind == Outcome::Kind::Completed);
    auto const before = valuesNow();

    // Its preset resets what the user has set, so all of that comes back.
    CHECK(prompt.setPreset(Config).kind == Outcome::Kind::Completed);
    CHECK(settings.get("Prompt.spacing") == PropertyValue { int64_t { 1 } });
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(valuesNow() == before);
    CHECK(prompt.indicator() == "> ");

    // But what the user sets meanwhile stays.
    CHECK(prompt.setPreset(Config).kind == Outcome::Kind::Completed);
    REQUIRE(settings.set("Prompt.layout", PropertyCase { 2 }) == PropertyChange::Made);
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(settings.settings().prompt.name == "endo-signature");
    CHECK(settings.get("Prompt.layout") == PropertyValue { PropertyCase { 2 } });
    CHECK(settings.get("Prompt.spacing") == PropertyValue { int64_t { 0 } });
}

TEST_CASE("PropertyFunctions.a_failure_is_told_once")
{
    constexpr auto Failing = std::string_view {
        R"((callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 1)
            (arith div 1 @1:1-1:9 (marks (0 overflow) (1 divisionByZero)) (int 1 1 @1:1-1:9) (int 0 1 @1:1-1:9))))"
    };
    auto prompt = PropertyPrompt {};
    CHECK(prompt.setIndicator("> ", Failing).kind == Outcome::Kind::Completed);
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(prompt.indicator() == std::nullopt);
    REQUIRE(prompt.messages.all.size() == 1);
    CHECK(prompt.messages.all.front().starts_with("Prompt.indicator: "));

    // Another function is another failure.
    CHECK(prompt.setIndicator("> ", Failing).kind == Outcome::Kind::Completed);
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(prompt.messages.all.size() == 2);
}

TEST_CASE("PropertyFunctions.a_function_that_never_ends_is_given_up")
{
    auto prompt = PropertyPrompt {};
    CHECK(prompt.setIndicator("> ", EndlessLoop).kind == Outcome::Kind::Completed);
    for ([[maybe_unused]] auto const& _: std::vector<int>(PropertyFunctions::MostTimeouts))
        CHECK(prompt.indicator() == std::nullopt);
    // It would take longer than the limit if it was still called.
    auto const start = std::chrono::steady_clock::now();
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(std::chrono::steady_clock::now() - start < PropertyPrompt::Budget);
    CHECK(prompt.messages.all.size() == 1);

    CHECK(prompt.setIndicator("> ").kind == Outcome::Kind::Completed);
    CHECK(prompt.indicator() == "> ");
}

TEST_CASE("PropertyFunctions.a_slow_function_does_not_switch_off_the_others")
{
    auto prompt = PropertyPrompt {};
    auto const color = [&] {
        return prompt.functions.value("Prompt.colorPath");
    };
    // Whenever it is asked, the spacing becomes 0.
    CHECK(prompt
              .setFunction("Prompt.colorPath",
                           "#111111",
                           R"((callDirect (builtin "Prompt.set") 0 @1:1-1:9 (typeArgs 1)
                               (string "Prompt.spacing" 2 @1:1-1:9) (int 0 1 @1:1-1:9)))")
              .kind
          == Outcome::Kind::Completed);
    CHECK(color() == "#111111");
    CHECK(prompt.settings.set("Prompt.spacing", int64_t { 1 }) == PropertyChange::Made);
    CHECK(prompt.setIndicator("> ", EndlessLoop).kind == Outcome::Kind::Completed);
    // The first one uses up all the time, so the other one shows what it gave before.
    for ([[maybe_unused]] auto const& _: std::vector<int>(PropertyFunctions::MostTimeouts))
    {
        CHECK(prompt.indicator() == std::nullopt);
        CHECK(color() == "#111111");
        CHECK(prompt.settings.get("Prompt.spacing") == PropertyValue { int64_t { 1 } });
    }
    // Then the slow one is given up. The other one was never slow, and is asked again.
    CHECK(prompt.indicator() == std::nullopt);
    CHECK(color() == "#111111");
    CHECK(prompt.settings.get("Prompt.spacing") == PropertyValue { int64_t { 0 } });
    REQUIRE(prompt.messages.all.size() == 1);
    CHECK(prompt.messages.all.front().starts_with("Prompt.indicator: "));
}
