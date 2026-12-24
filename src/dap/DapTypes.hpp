// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <debugger/DebugSession.hpp>
#include <nlohmann/json.hpp>

/// @file DapTypes.hpp
/// What the messages of the Debug Adapter Protocol contain, as far as Endo's debugger uses it. The names are
/// those of the protocol. What a client sends is only read, and what it gets is only written.

namespace endo::dap
{

/// How a client counts and names things.
struct InitializeArguments
{
    bool linesStartAt1 = true;       ///< Whether the first line is 1, and not 0.
    bool columnsStartAt1 = true;     ///< The same for columns.
    std::string pathFormat = "path"; ///< `path` or `uri`.
};

/// What `launch` asks for.
struct LaunchArguments
{
    std::string program;           ///< The path of the file.
    std::vector<std::string> args; ///< What the program sees as its arguments.
    bool stopOnEntry = false;      ///< Whether to stop before the first line.
    bool noDebug = false;          ///< Whether to run without any stop.
};

/// A breakpoint that a client wants.
struct SourceBreakpoint
{
    int line = 0;                            ///< The line, counted from 1.
    std::optional<std::string> condition;    ///< An expression that has to be true.
    std::optional<std::string> hitCondition; ///< How often it has to be reached, see hitRuleOf().
    std::optional<std::string> logMessage;   ///< What to print instead of stopping.
};

/// What `setBreakpoints` asks for. The breakpoints replace all that the file had.
struct SetBreakpointsArguments
{
    std::string path;                          ///< The path of the file; empty if it has none.
    std::vector<SourceBreakpoint> breakpoints; ///< In the order in which they are answered.
};

/// What became of a breakpoint.
struct Breakpoint
{
    uint32_t id = 0;                    ///< Names it in later events; 0 if nobody will.
    bool verified = false;              ///< Whether the program can stop there.
    int line = 0;                       ///< Where it is; not always where it was wanted.
    std::optional<std::string> message; ///< Why it is not verified, or what is wrong with it.
};

/// A function that is running.
struct StackFrame
{
    int id = 0;                      ///< Valid until the program goes on.
    std::string name;                ///< The function.
    std::optional<std::string> path; ///< Its file; nothing for code without a source.
    int line = 0;                    ///< Counted from 1; 0 without a source.
    int column = 0;                  ///< As the line.
};

/// Variables that belong together.
struct Scope
{
    std::string name;                ///< What the client shows above them.
    uint32_t variablesReference = 0; ///< What to ask `variables` for.
    std::string presentationHint;    ///< `arguments`, `locals` and the like; may be empty.
};

/// A variable and its value.
struct Variable
{
    std::string name;                ///< The name.
    std::string value;               ///< The value as text.
    std::string type;                ///< The type as text; may be empty.
    uint32_t variablesReference = 0; ///< What to ask `variables` for its parts; 0 if there are none.
};

/// Reads a SourceBreakpoint::hitCondition: a number, which means exactly that often, or one behind `==`, `<`,
/// `<=`, `>`, `>=` or `%`.
/// @param text What the user has written.
/// @return The rule; nothing if it is something else.
[[nodiscard]] std::optional<debugger::HitRule> hitRuleOf(std::string_view text);

// Each throws nlohmann::json::exception if a member has the wrong type, or a necessary one is missing.
void from_json(nlohmann::json const& json, InitializeArguments& arguments);
void from_json(nlohmann::json const& json, LaunchArguments& arguments);
void from_json(nlohmann::json const& json, SourceBreakpoint& breakpoint);
void from_json(nlohmann::json const& json, SetBreakpointsArguments& arguments);

void to_json(nlohmann::json& json, Breakpoint const& breakpoint);
void to_json(nlohmann::json& json, StackFrame const& frame);
void to_json(nlohmann::json& json, Scope const& scope);
void to_json(nlohmann::json& json, Variable const& variable);

} // namespace endo::dap
