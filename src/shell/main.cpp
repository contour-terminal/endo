// SPDX-License-Identifier: Apache-2.0
#include <endo-language/LogCategories.hpp>
#include <endo-language/LogConfig.hpp>

#include <lsp/LspServer.hpp>

#include <core/Environment.hpp>
#include <core/log/LogStore.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>

#include <array>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <print>
#include <span>
#include <string>
#include <string_view>

#include <commands/BuiltinProcess.hpp>
#include <dap/DapServer.hpp>

#if defined(_WIN32)
    #include <windows.h>
#endif

#if defined(ENDO_BUILTIN_CRARHDUMP)
    #include "CrashHandler.hpp"
#endif
#include <shell/EndoVersion.hpp>

#include "CheckCommand.hpp"
#include "CompileCommand.hpp"
#include "FormatCommand.hpp"
#include "HelpPrinter.hpp"
#include "ModuleFolders.hpp"
#include "Shell.hpp"
    #include "engine/EngineCommand.hpp"
    #include "interactive/InteractiveCommand.hpp"
    #include <format/StrictFormatter.hpp>
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
    #include <agent/RunCommand.hpp>
    #include <agent/auth/LoginCommand.hpp>
    #include <agent/providers/local/ModelsCommand.hpp>
    #include <agent/tracing/TraceReplay.hpp>
#endif

    #include <lsp/StrictLspServer.hpp>

    #include <filesystem>
    #include <ranges>
    #include <utility>
    #include <vector>

    #if defined(_WIN32)
        #include <cstdio>
        #include <tuple>

        #include <fcntl.h>
        #include <io.h>
    #endif

using namespace std::string_view_literals;

namespace
{

void printLogCategories()
{
    std::print("Available log categories:\n\n");
    std::print("  {:<20} {:<10} {}\n", "Name", "State", "Description");
    std::print("  {:-<20} {:-<10} {:-<40}\n", "", "", "");

    for (auto const& cat: core::log::get())
    {
        auto const& category = cat.get();
        auto const state = category.isEnabled() ? "enabled"sv : "disabled"sv;
        std::print("  {:<20} {:<10} {}\n", category.name(), state, category.description());
    }
    std::print("\n");
}

struct ParsedArgs
{
    bool showHelp = false;
    bool showVersion = false;
    bool showLogList = false;
    bool launchLsp = false;
    bool launchDap = false;
    bool checkOnly = false;
    bool unusedDetection = false;
    std::string_view logPatterns;
    std::string_view command;
    std::vector<std::string_view> commandArgs; ///< Arguments after -c command ($1, $2, ...)
    std::string_view scriptFile;
    std::vector<std::string_view> scriptArgs; ///< Arguments after script file ($1, $2, ...)
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
    std::optional<std::string> agentTracePath; ///< Agent trace file path (nullopt = disabled).
#endif
    std::optional<std::string> logFile;        ///< Log file path for protocol messages (DAP, etc.).
    std::vector<std::string_view> modulePaths; ///< Additional module search paths (--module-path).
    bool noProfile = false;                    ///< Skip loading init.endo profile.
    std::string_view outputFile;               ///< -o/--output: compile to .wasm/.wat instead of executing.
    bool optimizeOutput = false;               ///< -O: optimize the compiled output module.
    bool isIsoline = false;                    ///< --engine=isoline: use the new engine.
    bool readsLines = false;                   ///< --lines: hidden, runs the lines of standard input.
    bool wasmNoTailCall = false;               ///< Lower tail calls as plain calls (older WASM runtimes).
};

/// Tries to extract the value for a long option.
///
/// Supports both `--key=value` (returns the part after '=') and `--key value`
/// (consumes the next argument). Returns std::nullopt when the option name does
/// not match. Prints an error and exits when the option matches but no value is
/// available.
std::optional<std::string_view> consumeOptionValue(std::string_view arg,
                                                   std::string_view name,
                                                   size_t& i,
                                                   std::span<char const* const> args)
{
    // --key=value form
    if (arg.starts_with(name) && arg.size() > name.size() && arg[name.size()] == '=')
        return arg.substr(name.size() + 1);

    // --key value form
    if (arg == name)
    {
        if (i + 1 < args.size())
            return std::string_view(args[++i]);

        std::print(stderr, "{} requires a value\n", name);
        std::print(stderr, "Try '--help' for more information.\n");
        std::exit(EXIT_FAILURE);
    }

    return std::nullopt;
}

/// Tells whether an option is one that other programs give every shell, such as `-l`, `-i` or `-lc`.
/// @param arg The option.
/// @param last What it has to end with behind those letters.
bool isOptionOfShells(std::string_view arg, std::string_view last = "")
{
    if (arg == "--login" && last.empty())
        return true;
    if (!arg.starts_with('-') || !arg.ends_with(last))
        return false;
    auto const letters = arg.substr(1, arg.size() - 1 - last.size());
    return !letters.empty() && letters.find_first_not_of("il") == std::string_view::npos;
}

/// @param parsed The options.
/// @return The folders where modules are looked for.
std::vector<std::filesystem::path> moduleFoldersFor(ParsedArgs const& parsed)
{
    return endo::moduleFolders(parsed.modulePaths | std::ranges::to<std::vector<std::filesystem::path>>(),
                               core::LiveEnvironment {});
}

/// Runs what the options ask for on Isoline.
/// @param parsed The options.
/// @return The exit code.
int runOnIsoline(ParsedArgs const& parsed)
{
    // Above all, a file that is only to be checked must not run.
    for (auto const& [option, isGiven]: { std::pair { "--check"sv, parsed.checkOnly },
                                          std::pair { "--unused-detection"sv, parsed.unusedDetection },
                                          std::pair { "-o"sv, !parsed.outputFile.empty() } })
        if (isGiven)
        {
            std::println(stderr, "endo: '{}' does not work with --engine=isoline yet", option);
            return EXIT_FAILURE;
        }

    auto const texts = [](std::vector<std::string_view> const& arguments) {
        return arguments | std::ranges::to<std::vector<std::string>>();
    };
    auto const folders = moduleFoldersFor(parsed);
    auto const options = endo::interactive::ShellOptions {
        .profile = parsed.noProfile ? endo::interactive::Profile::LeftOut : endo::interactive::Profile::Used,
        .moduleFolders = folders,
    };
    if (parsed.readsLines)
        return endo::engine::runLines(folders);
    if (!parsed.command.empty())
        return endo::interactive::runText(std::string { parsed.command }, texts(parsed.commandArgs), options);
    if (!parsed.scriptFile.empty())
        return endo::engine::runFile(parsed.scriptFile, texts(parsed.scriptArgs), folders);
    if (!core::platform::isTerminal(core::platform::standardInput()))
        return endo::engine::runInput(texts(parsed.scriptArgs), folders);
    return endo::interactive::runInteractive(options);
}

ParsedArgs parseArguments(std::span<char const* const> args)
{
    ParsedArgs result;

    for (size_t i = 1; i < args.size(); ++i)
    {
        std::string_view arg = args[i];

        if (arg == "-h" || arg == "--help")
        {
            result.showHelp = true;
        }
        else if (arg == "-v" || arg == "--version")
        {
            result.showVersion = true;
        }
        else if (arg == "--log-list")
        {
            result.showLogList = true;
        }
        else if (arg == "--lsp")
        {
            result.launchLsp = true;
        }
        else if (arg == "--dap")
        {
            result.launchDap = true;
        }
        else if (arg == "--check")
        {
            result.checkOnly = true;
        }
        else if (arg == "--unused-detection")
        {
            result.unusedDetection = true;
        }
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
        else if (arg == "--agent-trace")
        {
            result.agentTracePath = ""; // Empty = auto-generate path.
        }
        else if (auto tracePath = consumeOptionValue(arg, "--agent-trace", i, args))
        {
            result.agentTracePath = std::string(*tracePath);
        }
#endif
        else if (auto logFile = consumeOptionValue(arg, "--log-file", i, args))
        {
            result.logFile = std::string(*logFile);
        }
        else if (auto logPatterns = consumeOptionValue(arg, "--log", i, args))
        {
            result.logPatterns = *logPatterns;
        }
        else if (arg == "--no-profile")
        {
            result.noProfile = true;
        }
        else if (auto modulePath = consumeOptionValue(arg, "--module-path", i, args))
        {
            result.modulePaths.emplace_back(*modulePath);
        }
        else if (auto outputFile = consumeOptionValue(arg, "-o", i, args).or_else([&] {
                     return consumeOptionValue(arg, "--output", i, args);
                 }))
        {
            result.outputFile = *outputFile;
        }
        else if (arg == "-O")
        {
            result.optimizeOutput = true;
        }
        else if (arg == "--wasm-no-tail-call")
        {
            result.wasmNoTailCall = true;
        }
        else if (arg == "--engine=isoline")
        {
            result.isIsoline = true;
        }
        else if (result.isIsoline && arg == "--lines")
        {
            result.readsLines = true;
        }
        else if (result.isIsoline && isOptionOfShells(arg))
        {
            // Nothing to do: endo has no files that only a login shell reads, and it knows by itself whether
            // a user types.
        }
        else if ((arg == "-c" || (result.isIsoline && isOptionOfShells(arg, "c"))) && i + 1 < args.size())
        {
            result.command = args[++i];
            // Remaining arguments become $1, $2, ... for the command
            for (size_t j = i + 1; j < args.size(); ++j)
                result.commandArgs.emplace_back(args[j]);
            break; // Stop parsing after -c command and its args
        }
        else if (arg == "--")
        {
            // Everything after -- is script arguments (if script is set)
            for (size_t j = i + 1; j < args.size(); ++j)
                result.scriptArgs.emplace_back(args[j]);
            break;
        }
        else if (!arg.starts_with("-"))
        {
            result.scriptFile = arg;
            // Remaining arguments become $1, $2, ... for the script
            for (size_t j = i + 1; j < args.size(); ++j)
                result.scriptArgs.emplace_back(args[j]);
            break; // Stop parsing after script file and its args
        }
        else
        {
            std::print(stderr, "Unknown option: {}\n", arg);
            std::print(stderr, "Try '--help' for more information.\n");
            std::exit(EXIT_FAILURE);
        }
    }

    return result;
}

int executeScript(endo::Shell& shell,
                  std::string_view scriptPath,
                  std::span<std::string_view const> scriptArgs)
{
    // 1. Read the file, stripping a leading shebang line
    auto content = endo::compile::readScriptSource(scriptPath);
    if (!content)
    {
        std::print(stderr, "endo: {}\n", content.error());
        return EXIT_FAILURE;
    }

    // 3. Set up non-interactive mode
    shell.setInteractive(false);

    // 4. Set source file path for relative module resolution
    shell.setSourceFile(std::filesystem::canonical(std::string(scriptPath)));

    // 5. Set positional parameters ($0 = script, $1... = args)
    std::vector<std::string> params;
    params.emplace_back(scriptPath);
    for (auto const& arg: scriptArgs)
        params.emplace_back(arg);
    shell.setPositionalParameters(std::move(params));

    // 6. Execute (parser validates entire script before execution)
    return shell.execute(*content);
}

#if defined(_WIN32)
/// @brief Configures the Windows console and C runtime for UTF-8 encoding.
///
/// Sets both input and output console code pages to CP_UTF8 so that multi-byte
/// UTF-8 sequences are correctly interpreted. Also aligns the C/C++ locale.
/// Must be called before any I/O operations.
void setupWindowsUtf8()
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::setlocale(LC_ALL, ".UTF-8");
    // Keep numeric parsing/formatting locale-independent: the language always uses
    // '.' as the decimal separator (float literals, `{:g}` formatting), but
    // LC_ALL=".UTF-8" adopts the user's regional decimal separator. On locales that
    // use ',' (e.g. German) std::stod("3.14") would otherwise stop at the '.' and
    // yield 3.0, truncating every float / Size / TimeSpan literal.
    std::setlocale(LC_NUMERIC, "C");
}
#endif

} // namespace

int main(int argc, char const* argv[])
{
#if defined(_WIN32)
    setupWindowsUtf8();
#endif

#if defined(ENDO_BUILTIN_CRARHDUMP)
    endo::CrashHandler::initialize(std::string(endo::EndoVersionString).c_str());
#endif

    auto const args = std::span(argv, static_cast<size_t>(argc));
    auto const programName = args.empty() ? "endo"sv : std::string_view(args[0]);

    // A built-in command in a process of its own, for a job. It needs neither the shell nor an engine.
    if (!args.empty())
        if (auto const exitCode = endo::commands::runBuiltinProcess(args.subspan(1)))
            return *exitCode;

    // Handle `endo format <files>` before general argument parsing
    if (args.size() >= 2 && std::string_view(args[1]) == "format"sv)
    {
        auto const& files = core::platform::NativeFileSystem::instance();
        return endo::format::runFormatCommand(args.subspan(2), files, endo::format::formatStrict);
    }

    // Handle `endo check <files>` before general argument parsing. The option --check is something else.
    if (args.size() >= 2 && std::string_view(args[1]) == "check"sv)
    {
        auto const target = core::platform::isTerminal(core::platform::standardError())
                                ? endo::check::ErrorTarget::Terminal
                                : endo::check::ErrorTarget::Other;
        return endo::check::runCheckCommand(args.subspan(2),
                                            core::platform::NativeFileSystem::instance(),
                                            std::cout,
                                            std::cerr,
                                            endo::check::checkSettingsFor(core::LiveEnvironment {}, target));
    }

    // Handle `endo agent <subcommand>` before general argument parsing
    if (args.size() >= 2 && std::string_view(args[1]) == "agent"sv)
    {
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
        if (args.size() < 3)
        {
            std::print(stderr, "Usage: {} agent <command>\n", programName);
            std::print(stderr, "Available commands: login, status, logout, models, trace, run\n");
            return EXIT_FAILURE;
        }
        auto const subcommand = std::string_view(args[2]);
        auto const hint = (args.size() >= 4) ? std::string_view(args[3]) : ""sv;
        if (subcommand == "login")
            return endo::agent::runLoginCommand(hint);
        if (subcommand == "status")
            return endo::agent::runStatusCommand();
        if (subcommand == "logout")
            return endo::agent::runLogoutCommand(hint);
        if (subcommand == "trace" && hint == "replay" && args.size() >= 5)
            return endo::agent::runTraceReplay(std::string_view(args[4]));
        if (subcommand == "trace" && hint == "replay")
        {
            std::print(stderr, "Usage: {} agent trace replay <FILE>\n", programName);
            return EXIT_FAILURE;
        }
        if (subcommand == "models")
            return endo::agent::local::runModelsCommand(args.subspan(3));
        if (subcommand == "run")
        {
            auto const runArgs = args.subspan(3);
            auto parsedRun = endo::agent::parseAgentRunArgs(runArgs);
            if (!parsedRun.has_value())
            {
                std::print(stderr, "endo agent run: {}\n", parsedRun.error());
                return EXIT_FAILURE;
            }
            auto shell = endo::Shell {};
            shell.setInteractive(false);
            shell.loadInitScript();
            return shell.runAgentHeadless(*parsedRun);
        }
        std::print(stderr, "Unknown agent command: {}\n", subcommand);
        std::print(stderr, "Available commands: login, status, logout, models, trace, run\n");
        return EXIT_FAILURE;
#else
        std::print(stderr, "endo: agent features are not available in this build\n");
        return EXIT_FAILURE;
#endif
    }

    auto const parsed = parseArguments(args);

    // Handle --log option first (patterns are stored for lazy category initialization)
    if (!parsed.logPatterns.empty())
    {
        endo::log::Config::instance().setPatterns(parsed.logPatterns);
        // Enable the console sink so log output is visible
        core::log::Sink::console().setEnabled(true);
    }

    // Register all known log categories so they appear in --log-list
    endo::log::registerAllCategories();

    if (parsed.showHelp)
    {
        endo::printHelp();
        return EXIT_SUCCESS;
    }

    if (parsed.showVersion)
    {
        endo::printVersion();
        std::print("{}\n", endo::engine::describeEngine());
        return EXIT_SUCCESS;
    }

    if (parsed.showLogList)
    {
        printLogCategories();
        return EXIT_SUCCESS;
    }

    // Options that the new language does not have, or does not have yet.
    struct GoneOption
    {
        bool isGiven;
        std::string_view message;
    };

    auto const gone = std::to_array<GoneOption>({
        { .isGiven = !parsed.outputFile.empty() || parsed.optimizeOutput || parsed.wasmNoTailCall,
          .message = "compiling to WebAssembly is gone for now, see "
                     "https://github.com/contour-terminal/endo/issues/206" },
        { .isGiven = parsed.launchDap,
          .message =
              "the debugger is gone for now, see https://github.com/contour-terminal/endo/issues/207" },
        { .isGiven = parsed.checkOnly, .message = "--check is replaced by: endo check FILE" },
        { .isGiven = parsed.unusedDetection,
          .message = "--unused-detection is replaced by: endo check FILE" },
    });
    for (auto const& option: gone)
        if (option.isGiven)
        {
            std::print(stderr, "endo: {}\n", option.message);
            return EXIT_FAILURE;
        }

    // Handle --lsp mode (launch LSP server over stdio)
    if (parsed.launchLsp)
    {
    #if defined(_WIN32)
        // The protocol counts bytes, and Windows writes each line feed as two of them otherwise.
        std::ignore = _setmode(_fileno(stdin), _O_BINARY);
        std::ignore = _setmode(_fileno(stdout), _O_BINARY);
    #endif
        auto const files = core::platform::NativeFileSystem {};
        return endo::lsp::StrictLspServer {
            std::cin, std::cout, files, moduleFoldersFor(parsed), endo::EndoVersionString
        }
            .run();
    }

    // Handle --dap mode (launch DAP server over stdio)
    if (parsed.launchDap)
    {
        endo::dap::DapServer server;
        if (parsed.logFile.has_value())
            server.setLogFile(*parsed.logFile);
        return server.run();
    }

    if (parsed.isIsoline)
        return runOnIsoline(parsed);

    // Validate --check requires -c or script file
    if (parsed.checkOnly && parsed.command.empty() && parsed.scriptFile.empty())
    {
        std::print(stderr, "endo: --check requires -c <command> or a script file\n");
        return EXIT_FAILURE;
    }

    // Handle -o FILE: compile the script to WebAssembly instead of executing it
    if (!parsed.outputFile.empty())
    {
        if (parsed.scriptFile.empty())
        {
            std::print(stderr, "endo: -o requires a script file to compile\n");
            return EXIT_FAILURE;
        }
        return endo::compile::runCompileCommand({
            .scriptFile = parsed.scriptFile,
            .outputFile = parsed.outputFile,
            .optimize = parsed.optimizeOutput,
            .tailCalls = !parsed.wasmNoTailCall,
        });
    }

    auto shell = endo::Shell {};

    for (auto const& mp: parsed.modulePaths)
        shell.addModuleSearchPath(std::filesystem::path(mp));

#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
    if (parsed.agentTracePath.has_value())
        shell.setAgentTracePath(*parsed.agentTracePath);
#endif

    if (parsed.checkOnly)
        shell.setCheckOnly(true);

    if (parsed.unusedDetection)
        shell.setUnusedValueDetection(true);

    if (parsed.noProfile)
        shell.setNoProfile(true);

    // Handle -c command with optional arguments
    if (!parsed.command.empty())
    {
        shell.setInteractive(false);

        // Set positional parameters: $0 = "endo", $1... = commandArgs
        std::vector<std::string> params;
        params.emplace_back(programName);
        for (auto const& arg: parsed.commandArgs)
            params.emplace_back(arg);
        shell.setPositionalParameters(std::move(params));

        return shell.execute(std::string(parsed.command));
    }

    // Handle script file with optional arguments
    if (!parsed.scriptFile.empty())
    {
        return executeScript(shell, parsed.scriptFile, parsed.scriptArgs);
    }

    // Interactive mode
    return shell.run();
}
