// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SettingsOfShell.hpp>
#include <shell/ui/PromptColorResolver.hpp>
#include <shell/ui/PromptPresets.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <limits>
#include <new>
#include <ranges>
#include <variant>

namespace endo::engine
{

namespace
{
    using runtime::PropertyCase;
    using runtime::PropertyChange;
    using runtime::PropertyValue;

    /// The names that promptPreset() knows, in the order of the cases of `Prompt.Preset`.
    constexpr auto PresetNames = std::to_array<std::string_view>({
        "minimal-arrow",
        "lambda-clean",
        "opencode-bar",
        "powerline",
        "transient",
        "dashboard",
        "boxed-module",
        "gradient-glow",
        "context-adaptive",
        "endo-signature",
    });

    /// How many cases the unions have whose order is that of the enumeration.
    constexpr auto LayoutCases = uint32_t { 4 };
    constexpr auto SeparatorCases = uint32_t { 5 };
    constexpr auto TransientCases = uint32_t { 3 };

    constexpr auto IndicatorName = std::string_view { "Prompt.indicator" };

    /// A color that a function gives.
    struct ColorRow
    {
        std::string_view name; ///< The property.
        std::string_view key;  ///< What the prompt calls it, see PromptColorOverrides::colorFns.
    };

    constexpr auto Colors = std::to_array<ColorRow>({
        { .name = "Prompt.colorPath", .key = "path" },
        { .name = "Prompt.colorGitClean", .key = "git_clean" },
        { .name = "Prompt.colorGitDirty", .key = "git_dirty" },
        { .name = "Prompt.colorGitStaged", .key = "git_staged" },
        { .name = "Prompt.colorIndicator", .key = "indicator" },
        { .name = "Prompt.colorIndicatorError", .key = "indicator_error" },
        { .name = "Prompt.colorExitCode", .key = "exit_code" },
        { .name = "Prompt.colorDuration", .key = "duration" },
        { .name = "Prompt.colorHostname", .key = "hostname" },
        { .name = "Prompt.colorUsername", .key = "username" },
        { .name = "Prompt.colorSeparator", .key = "separator" },
        { .name = "Prompt.colorBadge", .key = "badge" },
        { .name = "Prompt.colorBadgeText", .key = "badge_text" },
        { .name = "Prompt.colorClock", .key = "clock" },
    });

    /// A preset, with the names of the properties whose functions the prompt asks before it.
    PromptConfig presetWithFunctions(std::string_view name, core::tui::ColorScheme scheme)
    {
        auto config = promptPreset(name, scheme);
        config.indicatorFn = std::string { IndicatorName };
        for (auto const& color: Colors)
            config.colorOverrides.colorFns.emplace(color.key, color.name);
        return config;
    }

    /// What a property is set in.
    struct Target
    {
        ShellSettings& settings;
        core::tui::ColorScheme scheme;
    };

    using Getter = PropertyValue (*)(ShellSettings const&);
    using Setter = PropertyChange (*)(Target, PropertyValue const&);

    /// A property, and where it is kept.
    struct PropertyRow
    {
        PropertyDescription description;
        Getter get = nullptr; ///< Null if it cannot be read.
        Setter set = nullptr; ///< Null if it cannot be set.
    };

    /// Lets a setter only see a value of its type.
    template <typename Value, void (*Apply)(ShellSettings&, Value const&)>
    PropertyChange setAs(Target target, PropertyValue const& value)
    {
        auto const* const known = std::get_if<Value>(&value);
        if (known == nullptr)
            return PropertyChange::Refused;
        Apply(target.settings, *known);
        return PropertyChange::Made;
    }

    template <bool ShellSettings::* Member>
    constexpr PropertyRow flag(std::string_view name)
    {
        return { .description = { .name = name, .type = "bool", .use = PropertyUse::Plain },
                 .get = [](ShellSettings const& settings) { return PropertyValue { settings.*Member }; },
                 .set = setAs<bool, [](ShellSettings& settings, bool const& value) {
                     settings.*Member = value;
                 }> };
    }

    /// A number, which is brought between two limits.
    template <auto Member, int64_t Least, int64_t Most>
    constexpr PropertyRow number(std::string_view name)
    {
        return { .description = { .name = name, .type = "i64", .use = PropertyUse::Plain },
                 .get =
                     [](ShellSettings const& settings) {
                         return PropertyValue { static_cast<int64_t>(settings.prompt.*Member) };
                     },
                 .set = setAs<int64_t, [](ShellSettings& settings, int64_t const& value) {
                     auto& place = settings.prompt.*Member;
                     place = static_cast<std::remove_reference_t<decltype(place)>>(
                         std::clamp(value, Least, Most));
                 }> };
    }

    /// A union whose cases are the values of an enumeration, in the same order.
    template <auto Member, uint32_t Count>
    constexpr PropertyRow choice(std::string_view name, std::string_view type)
    {
        return { .description = { .name = name, .type = type, .use = PropertyUse::Plain },
                 .get =
                     [](ShellSettings const& settings) {
                         return PropertyValue { PropertyCase {
                             .number = static_cast<uint32_t>(settings.prompt.*Member) } };
                     },
                 .set =
                     [](Target target, PropertyValue const& value) {
                         auto const* const known = std::get_if<PropertyCase>(&value);
                         if (known == nullptr || known->number >= Count)
                             return PropertyChange::Refused;
                         auto& place = target.settings.prompt.*Member;
                         place = static_cast<std::remove_reference_t<decltype(place)>>(known->number);
                         return PropertyChange::Made;
                     } };
    }

    constexpr PropertyRow function(std::string_view name)
    {
        return { .description = { .name = name, .type = "unit -> str", .use = PropertyUse::Function } };
    }

    PropertyValue presetOf(ShellSettings const& settings)
    {
        auto const names = std::span { PresetNames };
        auto const found = std::ranges::find(names, settings.prompt.name);
        return PropertyCase { .number = static_cast<uint32_t>(found - names.begin()) };
    }

    PropertyChange setPreset(Target target, PropertyValue const& value)
    {
        auto const* const known = std::get_if<PropertyCase>(&value);
        if (known == nullptr || known->number >= PresetNames.size())
            return PropertyChange::Refused;
        target.settings.prompt = presetWithFunctions(std::span { PresetNames }[known->number], target.scheme);
        return PropertyChange::MadeWithoutFunctions;
    }

    PropertyValue backgroundOf(ShellSettings const& settings)
    {
        auto const& colors = settings.prompt.colorOverrides;
        if (colors.transparentBackground)
            return std::string { "transparent" };
        return colors.background ? formatColorSpec(*colors.background) : std::string { "theme" };
    }

    /// Sets the color behind the prompt. A text that is no single color changes nothing.
    void setBackground(ShellSettings& settings, std::string const& value)
    {
        auto& colors = settings.prompt.colorOverrides;
        auto color = parseColorSpec(value);
        auto const isTransparent = value == "transparent";
        if (!isTransparent && value != "theme" && (!color || color->isGradient()))
            return;
        colors.transparentBackground = isTransparent;
        colors.background = std::move(color);
    }

    constexpr auto NoLimit = std::numeric_limits<int64_t>::max();

    constexpr auto ValueRows = std::to_array<PropertyRow>({
        { .description = { .name = "Prompt.preset", .type = "Prompt.Preset", .use = PropertyUse::Plain },
          .get = presetOf,
          .set = setPreset },
        function(IndicatorName),
        choice<&PromptConfig::layout, LayoutCases>("Prompt.layout", "Prompt.Layout"),
        choice<&PromptConfig::separator, SeparatorCases>("Prompt.separator", "Prompt.Separator"),
        choice<&PromptConfig::transient, TransientCases>("Prompt.transient", "Prompt.Transient"),
        number<&PromptConfig::durationThresholdMs, 0, NoLimit>("Prompt.durationThreshold"),
        number<&PromptConfig::promptSpacing, 0, 1>("Prompt.spacing"),
        number<&PromptConfig::exitConfirmTimeoutMs, 0, NoLimit>("Shell.exitConfirmTimeout"),
        flag<&ShellSettings::lsIcons>("Shell.lsIcons"),
        flag<&ShellSettings::lsDirectorySlash>("Shell.lsDirectorySlash"),
        flag<&ShellSettings::hyperlinks>("Shell.hyperlinks"),
        flag<&ShellSettings::integration>("Shell.integration"),
        { .description = { .name = "Shell.isInteractive", .type = "bool", .use = PropertyUse::ReadOnly },
          .get = [](ShellSettings const& settings) { return PropertyValue { settings.isInteractive }; } },
        { .description = { .name = "Prompt.colorBackground", .type = "str", .use = PropertyUse::Plain },
          .get = backgroundOf,
          .set = setAs<std::string, setBackground> },
    });

    constexpr auto Rows = [] {
        auto all = std::array<PropertyRow, ValueRows.size() + Colors.size()> {};
        std::ranges::copy(ValueRows, all.begin());
        std::ranges::transform(Colors,
                               std::span { all }.subspan(ValueRows.size()).begin(),
                               [](ColorRow const& color) { return function(color.name); });
        return all;
    }();

    constexpr auto Descriptions = [] {
        auto all = std::array<PropertyDescription, Rows.size()> {};
        std::ranges::transform(Rows, all.begin(), &PropertyRow::description);
        return all;
    }();

    /// The names of those with a value that can be set. The preset, which changes others, is the first.
    constexpr auto SettableNames = [] {
        constexpr auto IsSettable = [](PropertyRow const& row) {
            return row.description.use == PropertyUse::Plain;
        };
        auto all = std::array<std::string_view, std::ranges::count_if(ValueRows, IsSettable)> {};
        std::ranges::copy(
            ValueRows | std::views::filter(IsSettable)
                | std::views::transform([](PropertyRow const& row) { return row.description.name; }),
            all.begin());
        return all;
    }();
    static_assert(SettableNames.front() == "Prompt.preset");

    PropertyRow const* findRow(std::string_view name) noexcept
    {
        auto const rows = std::span { Rows };
        auto const row = std::ranges::find(
            rows, name, [](PropertyRow const& candidate) { return candidate.description.name; });
        return row != rows.end() ? &*row : nullptr;
    }
} // namespace

std::span<PropertyDescription const> describeProperties() noexcept
{
    return Descriptions;
}

SettingsOfShell::SettingsOfShell(core::tui::ColorScheme scheme, bool isInteractive):
    _settings { .prompt = presetWithFunctions(PresetNames.back(), scheme), .isInteractive = isInteractive },
    _scheme { scheme }
{
}

PropertyChange SettingsOfShell::set(std::string_view name, PropertyValue const& value) noexcept
{
    auto const* const row = findRow(name);
    if (row == nullptr || row->set == nullptr)
        return PropertyChange::Refused;
    try
    {
        auto const change = row->set({ .settings = _settings, .scheme = _scheme }, value);
        _hasChanged = _hasChanged || change != PropertyChange::Refused;
        return change;
    }
    catch (std::bad_alloc const&)
    {
        // Rather an old setting than no shell.
        return PropertyChange::Made;
    }
}

std::optional<PropertyValue> SettingsOfShell::get(std::string_view name) noexcept
{
    auto const* const row = findRow(name);
    if (row == nullptr || row->get == nullptr)
        return std::nullopt;
    try
    {
        return row->get(_settings);
    }
    catch (std::bad_alloc const&)
    {
        return std::nullopt;
    }
}

std::span<std::string_view const> SettingsOfShell::names() const noexcept
{
    return SettableNames;
}

void SettingsOfShell::setColorScheme(core::tui::ColorScheme scheme)
{
    auto preset = promptPreset(_settings.prompt.name, scheme);
    // Nothing else of a preset depends on it, and no property sets these two.
    _settings.prompt.auroraBackground = std::move(preset.auroraBackground);
    _settings.prompt.colorOverrides.path = std::move(preset.colorOverrides.path);
    _scheme = scheme;
    _hasChanged = true;
}

std::optional<std::string> PropertyFunctions::value(std::string const& name)
{
    auto const function = _engine->functionOf(name);
    if (!function)
        return std::nullopt;
    auto& record = _records[name];
    if (record.function.lock() != function)
        record = Record { .function = function };
    if (record.timeouts >= MostTimeouts)
        return std::nullopt;
    if (_left <= std::chrono::milliseconds::zero())
        return record.last;

    auto const given = _left;
    auto const start = std::chrono::steady_clock::now();
    auto result = _engine->callProperty(name, given);
    _left -= std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    if (result)
    {
        record.timeouts = 0;
        record.last = *std::move(result);
        if (record.last && record.last->empty())
            record.last.reset();
        return record.last;
    }
    auto const& outcome = result.error();
    // The user knows of their own Ctrl-C.
    if (outcome.kind == Outcome::Kind::Cancelled)
        return record.last;
    auto const wasTooLong = outcome.kind == Outcome::Kind::Abandoned;
    if (wasTooLong && given < _budget / 2)
        return record.last;
    record.timeouts = wasTooLong ? record.timeouts + 1 : 0;
    if (!wasTooLong)
        record.last.reset();
    if (!std::exchange(record.wasTold, true))
        _messages->show(
            std::format("{}: {}", name, outcome.message.empty() ? "the function failed" : outcome.message));
    return record.last;
}

} // namespace endo::engine
