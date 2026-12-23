// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/BuiltinSpecs.hpp>

#include <string>
#include <utility>

#include <commands/PromptCommands.hpp>

namespace endo
{

CommandSpec specOf(commands::CommandDescription const& command)
{
    CommandSpec spec;
    spec.command = std::string(command.name);
    spec.description = std::string(command.briefDescription);

    // Convert options
    for (auto const& opt: command.options)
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
    if (!command.positionalQuery.queryTag.empty())
    {
        auto overrides = std::vector<std::pair<std::string, std::string>> {};
        if (!command.positionalQuery.overrideFlag.empty())
            overrides.emplace_back(std::string(command.positionalQuery.overrideFlag),
                                   std::string(command.positionalQuery.overrideQueryTag));
        spec.positionalArgs.push_back(
            ArgDef { .kind = ArgKind::DynamicQuery,
                     .description = std::string(command.positionalQuery.description),
                     .queryTag = std::string(command.positionalQuery.queryTag),
                     .repeatable = command.positionalQuery.repeatable,
                     .optionQueryOverrides = std::move(overrides) });
    }
    else if (command.acceptsFileArgs)
    {
        spec.positionalArgs.push_back(ArgDef {
            .kind = ArgKind::Path, .description = "File(s)", .repeatable = command.fileArgsRepeatable });
    }

    return spec;
}

std::vector<CommandSpec> createBuiltinSpecs(commands::Availability language)
{
    auto specs = std::vector<CommandSpec> {};
    for (auto const table: { commands::commandTable(), commands::promptCommandTable() })
        for (auto const& command: table)
            // The parser of CoreVM's language runs `which` itself, but with the same options.
            if (command.availability == commands::Availability::Everywhere
                || language == commands::Availability::StrictLanguage || command.name == "which")
                specs.push_back(specOf(command));
    return specs;
}

} // namespace endo
