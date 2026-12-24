// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <span>
#include <string_view>
#include <system_error>

#include <dap/DapTypes.hpp>

namespace endo::dap
{

namespace
{
    /// Reads a member that need not be there. `null` counts as absent, as some clients write it.
    template <typename Value>
    void readIfThere(nlohmann::json const& json, std::string_view name, Value& value)
    {
        if (auto const found = json.find(name); found != json.end() && !found->is_null())
            value = found->template get<Value>();
    }

    void readIfThere(nlohmann::json const& json, std::string_view name, std::optional<std::string>& value)
    {
        if (auto const found = json.find(name); found != json.end() && !found->is_null())
            value = found->get<std::string>();
    }

    [[nodiscard]] nlohmann::json sourceOf(std::string const& path)
    {
        return { { "name", std::filesystem::path { path }.filename().string() }, { "path", path } };
    }
} // namespace

std::optional<debugger::HitRule> hitRuleOf(std::string_view text)
{
    using enum debugger::HitComparison;

    struct Operator
    {
        std::string_view text;
        debugger::HitComparison comparison {};
    };

    // Those that start with another one stand before it.
    constexpr auto Operators = std::to_array<Operator>({ { .text = "==", .comparison = Equal },
                                                         { .text = "<=", .comparison = LessOrEqual },
                                                         { .text = ">=", .comparison = GreaterOrEqual },
                                                         { .text = "=", .comparison = Equal },
                                                         { .text = "<", .comparison = Less },
                                                         { .text = ">", .comparison = Greater },
                                                         { .text = "%", .comparison = Multiple } });
    auto const trimmed = [](std::string_view all) {
        auto const first = std::min(all.find_first_not_of(" \t"), all.size());
        all.remove_prefix(first);
        return all.substr(0, all.find_last_not_of(" \t") + 1);
    };
    text = trimmed(text);
    auto const rows = std::span { Operators };
    auto const row =
        std::ranges::find_if(rows, [&](Operator const& it) { return text.starts_with(it.text); });
    auto rule = debugger::HitRule {};
    if (row != rows.end())
    {
        rule.comparison = row->comparison;
        text = trimmed(text.substr(row->text.size()));
    }
    auto const* const end = text.data() + text.size();
    auto const [rest, error] = std::from_chars(text.data(), end, rule.number);
    if (error != std::errc {} || rest != end || (rule.comparison == Multiple && rule.number == 0))
        return std::nullopt;
    return rule;
}

void from_json(nlohmann::json const& json, InitializeArguments& arguments)
{
    readIfThere(json, "linesStartAt1", arguments.linesStartAt1);
    readIfThere(json, "columnsStartAt1", arguments.columnsStartAt1);
    readIfThere(json, "pathFormat", arguments.pathFormat);
}

void from_json(nlohmann::json const& json, LaunchArguments& arguments)
{
    json.at("program").get_to(arguments.program);
    readIfThere(json, "args", arguments.args);
    readIfThere(json, "stopOnEntry", arguments.stopOnEntry);
    readIfThere(json, "noDebug", arguments.noDebug);
}

void from_json(nlohmann::json const& json, SourceBreakpoint& breakpoint)
{
    json.at("line").get_to(breakpoint.line);
    readIfThere(json, "condition", breakpoint.condition);
    readIfThere(json, "hitCondition", breakpoint.hitCondition);
    readIfThere(json, "logMessage", breakpoint.logMessage);
}

void from_json(nlohmann::json const& json, SetBreakpointsArguments& arguments)
{
    readIfThere(json.at("source"), "path", arguments.path);
    readIfThere(json, "breakpoints", arguments.breakpoints);
}

void to_json(nlohmann::json& json, Breakpoint const& breakpoint)
{
    json = { { "verified", breakpoint.verified }, { "line", breakpoint.line } };
    if (breakpoint.id != 0)
        json["id"] = breakpoint.id;
    if (breakpoint.message)
        json["message"] = *breakpoint.message;
}

void to_json(nlohmann::json& json, StackFrame const& frame)
{
    json = { { "id", frame.id }, { "name", frame.name }, { "line", frame.line }, { "column", frame.column } };
    if (frame.path)
        json["source"] = sourceOf(*frame.path);
    else
        json["presentationHint"] = "subtle";
}

void to_json(nlohmann::json& json, Scope const& scope)
{
    json = { { "name", scope.name },
             { "variablesReference", scope.variablesReference },
             { "expensive", false } };
    if (!scope.presentationHint.empty())
        json["presentationHint"] = scope.presentationHint;
}

void to_json(nlohmann::json& json, Variable const& variable)
{
    json = { { "name", variable.name },
             { "value", variable.value },
             { "variablesReference", variable.variablesReference } };
    if (!variable.type.empty())
        json["type"] = variable.type;
}

} // namespace endo::dap
