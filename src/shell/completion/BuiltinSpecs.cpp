// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/BuiltinSpecs.hpp>
#include <shell/completion/CompositeQueryProvider.hpp>
#include <shell/completion/DirconfigSpec.hpp>
#include <shell/completion/GitSpec.hpp>
#include <shell/completion/HistorySpec.hpp>
#include <shell/completion/PathCommandQueryProvider.hpp>
#include <shell/completion/ProcessNameQueryProvider.hpp>

#include <algorithm>
#include <memory>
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

std::unique_ptr<CommandSpecCompleter> createCommandSpecCompleter(
    ProcessProvider& processProvider,
    PathCommandIndex const& pathCommands,
    core::platform::ProcessEnvironment const& env,
    commands::Availability language)
{
    // Git command spec completer (cmake/ssh/scp/ctest moved to scripted completers)
    auto specCompleter = std::make_unique<CommandSpecCompleter>();
    specCompleter->registerCommand(createGitSpec(), std::make_unique<GitQueryProvider>());
    // Builtin specs declare their dynamic queries by tag (CommandDescription::positionalQuery),
    // so hand each one every provider that builtins can draw on and let the tag pick. Selecting a
    // single provider at this site would mean a spec declaring a tag the chosen provider does not
    // serve completes to nothing -- silently, since exclusivity still suppresses FileCompleter.
    auto builtinQueryProvider = [&] {
        auto providers = std::vector<std::unique_ptr<CommandQueryProvider>> {};
        providers.push_back(std::make_unique<ProcessNameQueryProvider>(processProvider));
        providers.push_back(std::make_unique<PathCommandQueryProvider>(pathCommands, env));
        return std::make_unique<CompositeQueryProvider>(std::move(providers));
    };

    for (auto& spec: createBuiltinSpecs(language))
    {
        auto queryProvider = std::unique_ptr<CommandQueryProvider> {};
        if (std::ranges::any_of(spec.positionalArgs,
                                [](ArgDef const& arg) { return arg.kind == ArgKind::DynamicQuery; }))
            queryProvider = builtinQueryProvider();
        specCompleter->registerCommand(std::move(spec), std::move(queryProvider));
    }
    // Behind the others, whose entries for these commands have no subcommands.
    specCompleter->registerCommand(createDirconfigSpec(language), nullptr);
    specCompleter->registerCommand(createHistorySpec(), nullptr);
    return specCompleter;
}

} // namespace endo
