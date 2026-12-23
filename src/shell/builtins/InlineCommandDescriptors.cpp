// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>

#include <algorithm>
#include <format>
#include <iterator>
#include <vector>

namespace endo
{

namespace
{
    /// Adapts a Shell member implementing a builtin to InlineCommandDescriptor::ShellFunction.
    template <int (Shell::*Method)(CoreVM::CoreStringArray const&, core::platform::NativeHandle)>
    int invoke(Shell& shell, CoreVM::CoreStringArray const& args, core::platform::NativeHandle outputFd)
    {
        return (shell.*Method)(args, outputFd);
    }
} // namespace

// ---------------------------------------------------------------------------
// The master descriptor table — defined inside Shell member function
// to access private member function pointers.
// ---------------------------------------------------------------------------

std::span<InlineCommandDescriptor const> Shell::inlineCommandDescriptors()
{
    // clang-format off
    /// The builtins that need the shell itself. All others are in src/commands.
    /// Adding a new one: insert a single entry here + implement the executeInlineXxx function.
    static constexpr InlineCommandDescriptor ShellCommands[] = {
        { { .name = ".",         .briefDescription = "Execute a script in the current shell context.",
          .usageLine = ". FILE [ARGS...]",
          .options = {}, .acceptsFileArgs = true }, &invoke<&Shell::executeInlineSource> },
        { { .name = "dirconfig", .briefDescription = "Manage per-directory configuration.",
          .usageLine = "dirconfig SUBCOMMAND [PATH]" }, &invoke<&Shell::executeInlineDirConfig> },
        { { .name = "history",   .briefDescription = "Display or manage command history.",
          .usageLine = "history [N | search PATTERN | clear]" }, &invoke<&Shell::executeInlineHistory> },
        { { .name = "set-user-var", .briefDescription = "Publish a user variable to the terminal (OSC 1337 SetUserVar).",
          .usageLine = "set-user-var NAME VALUE" }, &invoke<&Shell::executeInlineSetUserVar> },
        { { .name = "source",    .briefDescription = "Execute a script in the current shell context.",
          .usageLine = "source FILE [ARGS...]",
          .options = {}, .acceptsFileArgs = true }, &invoke<&Shell::executeInlineSource> },
        { { .name = "source-env", .briefDescription = "Import environment from an external script.",
          .usageLine = "source-env SCRIPT [ARGS...]",
          .options = {}, .acceptsFileArgs = true, .fileArgsRepeatable = false }, &invoke<&Shell::executeInlineSourceEnv> },
    };
    // clang-format on

    static auto const table = [] {
        auto all = std::vector(std::begin(ShellCommands), std::end(ShellCommands));
        for (auto const& description: commands::commandTable())
            if (description.availability == commands::Availability::Everywhere)
                all.push_back({ description, nullptr });
        // findInlineBuiltin() searches by name.
        std::ranges::sort(all, {}, &InlineCommandDescriptor::name);
        return all;
    }();
    return table;
}

int InlineCommandDescriptor::execute(Shell& shell,
                                     CoreVM::CoreStringArray const& args,
                                     core::platform::NativeHandle outputFd,
                                     core::platform::NativeHandle stdinFd) const
{
    if (shellFunction != nullptr)
        return shellFunction(shell, args, outputFd);
    return shell.runCommand(*this, args, outputFd, stdinFd);
}

InlineCommandDescriptor const* Shell::findInlineBuiltin(std::string_view name)
{
    auto const table = inlineCommandDescriptors();
    auto const it = std::ranges::lower_bound(table, name, {}, &InlineCommandDescriptor::name);
    if (it == table.end() || it->name != name)
        return nullptr;
    return &*it;
}

// ---------------------------------------------------------------------------
// Completion spec generation
// ---------------------------------------------------------------------------

CommandSpec specFromInlineDescriptor(InlineCommandDescriptor const& desc)
{
    CommandSpec spec;
    spec.command = std::string(desc.name);
    spec.description = std::string(desc.briefDescription);

    // Convert options
    for (auto const& opt: desc.options)
    {
        OptionDef optDef;
        optDef.longName = std::string(opt.longFlag);
        optDef.shortName = std::string(opt.shortFlag);
        optDef.description = std::string(opt.description);
        optDef.valueKind = opt.takesValue ? OptionValueKind::String : OptionValueKind::None;
        spec.globalOptions.push_back(std::move(optDef));
    }

    // Always add --help
    spec.globalOptions.push_back(
        OptionDef { .longName = "--help", .shortName = "-h", .description = "Show help" });

    // Positional args
    if (!desc.positionalQuery.queryTag.empty())
    {
        auto overrides = std::vector<std::pair<std::string, std::string>> {};
        if (!desc.positionalQuery.overrideFlag.empty())
            overrides.emplace_back(std::string(desc.positionalQuery.overrideFlag),
                                   std::string(desc.positionalQuery.overrideQueryTag));
        spec.positionalArgs.push_back(ArgDef { .kind = ArgKind::DynamicQuery,
                                               .description = std::string(desc.positionalQuery.description),
                                               .queryTag = std::string(desc.positionalQuery.queryTag),
                                               .repeatable = desc.positionalQuery.repeatable,
                                               .optionQueryOverrides = std::move(overrides) });
    }
    else if (desc.acceptsFileArgs)
    {
        spec.positionalArgs.push_back(ArgDef {
            .kind = ArgKind::Path, .description = "File(s)", .repeatable = desc.fileArgsRepeatable });
    }

    return spec;
}

std::vector<CommandSpec> generateBuiltinCompletionSpecs(std::span<InlineCommandDescriptor const> descriptors)
{
    std::vector<CommandSpec> specs;
    specs.reserve(descriptors.size());

    for (auto const& desc: descriptors)
        specs.push_back(specFromInlineDescriptor(desc));

    return specs;
}

// ---------------------------------------------------------------------------
// LSP/completion builtin info generation
// ---------------------------------------------------------------------------

std::vector<BuiltinInfo> inlineBuiltinInfos(std::span<InlineCommandDescriptor const> descriptors)
{
    std::vector<BuiltinInfo> infos;
    infos.reserve(descriptors.size());

    for (auto const& desc: descriptors)
    {
        auto detail = std::format("**{}** -- builtin\n\n{}", desc.name, desc.briefDescription);
        infos.push_back(BuiltinInfo {
            .name = std::string(desc.name),
            .description = "builtin",
            .isProperty = false,
            .detail = std::move(detail),
        });
    }

    return infos;
}

std::unordered_set<std::string> inProcessInlineBuiltinNames(
    std::span<InlineCommandDescriptor const> descriptors)
{
    auto names = std::unordered_set<std::string> {};
    for (auto const& desc: descriptors)
        if (!desc.spawnsChild)
            names.emplace(desc.name);
    return names;
}

} // namespace endo
