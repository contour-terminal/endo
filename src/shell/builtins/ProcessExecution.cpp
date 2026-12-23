// SPDX-License-Identifier: Apache-2.0
#include <shell/Error.hpp>
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>
#include <shell/util/CommandResolver.hpp>
#include <shell/util/Suggestions.hpp>

#include <endo-language/LogCategories.hpp>
#include <endo-language/builtins/BuiltinSignatures.hpp>

#include <CoreVM/CoreVM.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/platform/Types.hpp>

#include <format>
#include <ranges>

#include <platform/Process.hpp>

#if !defined(_WIN32)
    #include <sys/wait.h>
#endif

namespace
{

auto& debugLog()
{
    return endo::log::shellDebug();
}

} // namespace

namespace endo
{

// ---------------------------------------------------------------------------
// .endo script execution (invoked when a command resolves to a .endo file)
// ---------------------------------------------------------------------------

int Shell::executeEndoScript(std::filesystem::path const& scriptPath)
{
    auto content = _fs.readFile(scriptPath.string());
    if (!content)
    {
        error("{}: {}", core::platform::normalizePath(scriptPath), content.error());
        return EXIT_FAILURE;
    }

    // Strip shebang line if present
    if (content->starts_with("#!"))
    {
        auto const pos = content->find('\n');
        if (pos != std::string::npos)
            *content = content->substr(pos + 1);
        else
            content->clear();
    }

    auto const savedSourceFile = _fsharpState.sourceFilePath;
    _fsharpState.sourceFilePath = _fs.weaklyCanonical(scriptPath);
    auto const result = withoutChildEnvironment(
        [&] { return executeConfigScript(*content, core::platform::normalizePath(scriptPath)); });
    _fsharpState.sourceFilePath = savedSourceFile;
    return result;
}

int Shell::executeEndoScript(std::filesystem::path const& scriptPath, std::span<std::string const> args)
{
    auto savedPositionalParams = _positionalParameters;
    _positionalParameters.clear();
    _positionalParameters.push_back(core::platform::normalizePath(scriptPath));
    for (auto const& arg: args)
        _positionalParameters.push_back(arg);

    auto const result = executeEndoScript(scriptPath);

    _positionalParameters = std::move(savedPositionalParams);
    return result;
}

void Shell::builtinRunScript(CoreVM::Params& context)
{
    auto const& path = context.getString(1);
    auto const exitCode = executeEndoScript(std::filesystem::path(path));
    context.setResult(static_cast<CoreVM::CoreNumber>(exitCode));
}

// ---------------------------------------------------------------------------
// Dispatch: non-piped commands
// ---------------------------------------------------------------------------

std::optional<int> Shell::tryExecuteInlineBuiltin(std::string_view program,
                                                  CoreVM::CoreStringArray const& args,
                                                  core::platform::NativeHandle outputFd,
                                                  core::platform::NativeHandle inputFd)
{
    auto const* desc = findInlineBuiltin(program);
    if (!desc)
        return std::nullopt;
    if (!desc->spawnsChild && rejectsEnvironmentBlockInProcess(program))
        return EXIT_FAILURE;
    return desc->execute(*this, args, outputFd, inputFd);
}

void Shell::builtinCallProcess(CoreVM::Params& context)
{
    CoreVM::CoreStringArray const& args = context.getStringArray(1);
    std::string const& program = args.at(0);

    // Get the effective output/input fds considering redirects
    core::platform::NativeHandle const outputFd =
        _redirectState.getEffectiveStdoutFd(_currentPipelineBuilder.defaultStdoutFd, _processManager);
    core::platform::NativeHandle const inputFd =
        _redirectState.getEffectiveStdinFd(_currentPipelineBuilder.defaultStdinFd, _processManager);

    // Handle inline builtins
    if (auto const exitCode = tryExecuteInlineBuiltin(program, args, outputFd, inputFd))
    {
        _exitCode = *exitCode;
        context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
        return;
    }

    // Check if this is a registered shell function
    if (_registeredFunctions.contains(program))
    {
        if (rejectsEnvironmentBlockInProcess(program))
        {
            context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
            return;
        }
        CoreVM::Function* fn = _currentProgram->findFunction(program);
        if (!fn)
        {
            error("{}: function not found (was it defined in a previous command?)", program);
            _exitCode = 127;
            context.setResult(static_cast<CoreVM::CoreNumber>(127));
            return;
        }

        auto savedPositionalParams = _positionalParameters;
        _positionalParameters.clear();
        _positionalParameters.push_back(program);
        for (auto const i: std::views::iota(1uz, args.size()))
            _positionalParameters.push_back(args.at(i));

        auto runner = CoreVM::Runner(
            fn, nullptr, &_globals, CoreVM::RuntimeConfig::defaultConfig(), instructionLogger());
        withoutChildEnvironment([&] { return runner.run(); });

        _positionalParameters = std::move(savedPositionalParams);

        context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
        return;
    }

    auto const programPath = resolveProgram(program);

    if (!programPath.has_value())
    {
        if (programPath.error() == ShellError::ProgramNotFound)
        {
            auto const& builtins = _promptLanguage.builtinCommandNames();
            auto candidates = std::vector<std::string_view>(builtins.begin(), builtins.end());
            auto const suggestions = SuggestionGenerator::suggestCommand(program, candidates);
            auto hint = suggestions.empty()
                            ? std::string {}
                            : std::format(" {}", SuggestionGenerator::formatDidYouMean(suggestions.front()));
            error("{}: {}{}", program, toString(programPath.error()), hint);
        }
        else
        {
            error("{}: {}", program, toString(programPath.error()));
        }
        _exitCode = EXIT_FAILURE;
        context.setResult(static_cast<CoreVM::CoreNumber>(EXIT_FAILURE));
        return;
    }

    // .endo files are executed in-process rather than spawned as external commands.
    if (programPath->extension() == ".endo")
    {
        // An environment block reaches only external programs; it cannot apply to this script.
        if (rejectsEnvironmentBlockInProcess(program))
        {
            context.setResult(static_cast<CoreVM::CoreNumber>(EXIT_FAILURE));
            return;
        }
        auto scriptArgs = std::vector<std::string>(args.begin() + 1, args.end());
        _exitCode = executeEndoScript(*programPath, scriptArgs);
        context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
        return;
    }

    SpawnConfig config;
    config.program = *programPath;
    config.arguments = std::vector<std::string>(args.begin() + 1, args.end());
    config.stdinFd = _currentPipelineBuilder.defaultStdinFd;
    config.stdoutFd = _currentPipelineBuilder.defaultStdoutFd;
    config.closeExtraFds = true;
    config.keepOpenFds = _procSubstExposedFds;

    applyChildEnvironment(config);
    applyRedirects(config);

    // Build command string for job table
    std::string command;
    for (auto const i: std::views::iota(0uz, args.size()))
    {
        if (i > 0)
            command += ' ';
        command += args.at(i);
    }

    auto const fgResult = runForeground(config, command);
    if (!fgResult.has_value())
    {
        error("Failed to run {}: {}", program, toString(fgResult.error()));
        _exitCode = EXIT_FAILURE;
        context.setResult(static_cast<CoreVM::CoreNumber>(EXIT_FAILURE));
        return;
    }

    _exitCode = fgResult->exitCode;
    if (fgResult->stopped)
        debugLog()()("child process stopped with signal {}\n", fgResult->exitCode);
    else
        debugLog()()("child process exited with code {}\n", int { _exitCode });

    context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
}

// ---------------------------------------------------------------------------
// Dispatch: piped commands
// ---------------------------------------------------------------------------

void Shell::builtinCallProcessShellPiped(CoreVM::Params& context)
{
    bool const lastInChain = context.getBool(1);
    CoreVM::CoreStringArray const& args = context.getStringArray(2);

    std::string const& program = args.at(0);

    // Handle inline builtins in pipeline — single table-driven dispatch
    if (auto const* desc = findInlineBuiltin(program))
    {
        auto const [stdinFd, stdoutFd] = _currentPipelineBuilder.requestShellPipe(lastInChain);
        _exitCode = !desc->spawnsChild && rejectsEnvironmentBlockInProcess(program)
                        ? EXIT_FAILURE
                        : desc->execute(*this, args, stdoutFd, stdinFd);
        finalizePipelineBuiltin(lastInChain, args, program, context);
        return;
    }

    auto const programPath = resolveProgram(program);

    if (!programPath.has_value())
    {
        if (programPath.error() == ShellError::ProgramNotFound)
        {
            auto const& builtins = _promptLanguage.builtinCommandNames();
            auto candidates = std::vector<std::string_view>(builtins.begin(), builtins.end());
            auto const suggestions = SuggestionGenerator::suggestCommand(program, candidates);
            auto hint = suggestions.empty()
                            ? std::string {}
                            : std::format(" {}", SuggestionGenerator::formatDidYouMean(suggestions.front()));
            error("{}: {}{}", program, toString(programPath.error()), hint);
        }
        else
        {
            error("{}: {}", program, toString(programPath.error()));
        }
        _exitCode = EXIT_FAILURE;
        context.setResult(static_cast<CoreVM::CoreNumber>(EXIT_FAILURE));
        _currentPipelineBuilder.closePipeFdsInParent();
        if (lastInChain)
            leavePipeline();
        return;
    }

    // .endo files are executed in-process rather than spawned as external commands.
    if (programPath->extension() == ".endo")
    {
        auto scriptArgs = std::vector<std::string>(args.begin() + 1, args.end());
        _exitCode = rejectsEnvironmentBlockInProcess(program) ? EXIT_FAILURE
                                                              : executeEndoScript(*programPath, scriptArgs);
        context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
        _currentPipelineBuilder.closePipeFdsInParent();
        if (lastInChain)
            leavePipeline();
        return;
    }

    auto const [stdinFd, stdoutFd] = _currentPipelineBuilder.requestShellPipe(lastInChain);

    SpawnConfig config;
    config.program = *programPath;
    config.arguments = std::vector<std::string>(args.begin() + 1, args.end());
    config.stdinFd = stdinFd;
    config.stdoutFd = stdoutFd;
    config.processGroup = !_currentProcessGroupPids.empty()
                              ? std::make_optional(_currentProcessGroupPids.front())
                              : std::make_optional<core::platform::ProcessId>(0);
    config.closeExtraFds = true;
    config.keepOpenFds = _procSubstExposedFds;

    applyChildEnvironment(config);
    applyRedirects(config);

    // Only the last program is waited for until it has started, and gets the terminal for the whole group
    // before that: the first ones already run, and stop if they read from the terminal too early.
    if (lastInChain)
        config.foregroundTerminal = _tty.inputFd();
    else
        config.startCheck = StartCheck::Skip;

    auto const spawnResult = _processManager.spawn(config);
    _currentPipelineBuilder.closePipeFdsInParent();
    if (!spawnResult.has_value())
    {
        error("Failed to spawn {}: {}", program, toString(spawnResult.error()));
        _exitCode = EXIT_FAILURE;
        // Those in front of it still have to be waited for.
        if (!lastInChain || _currentProcessGroupPids.empty())
        {
            if (lastInChain)
                _pipelineCommands.clear();
            context.setResult(static_cast<CoreVM::CoreNumber>(EXIT_FAILURE));
            return;
        }
    }
    else
    {
        _leftPid = _rightPid;
        _rightPid = spawnResult.value();
        _currentProcessGroupPids.push_back(spawnResult.value());
    }

    // Track command string for job table display
    std::string cmdString;
    for (auto const i: std::views::iota(0uz, args.size()))
    {
        if (i > 0)
            cmdString += ' ';
        cmdString += args.at(i);
    }
    _pipelineCommands.push_back(std::move(cmdString));

    if (lastInChain)
    {
#if !defined(_WIN32)
        // Build command string for job table from _pipelineCommands
        std::string command;
        for (auto const i: std::views::iota(0uz, _pipelineCommands.size()))
        {
            if (i > 0)
                command += " | ";
            command += _pipelineCommands[i];
        }

        // Process group leader is the first process
        core::platform::ProcessId const pgid = _currentProcessGroupPids.front();

        // Give terminal control to the pipeline's process group
        auto const setFgResult = _processManager.setForegroundPgrp(_tty.inputFd(), pgid);
        if (!setFgResult)
            debugLog()()("Failed to set foreground process group: {}", toString(setFgResult.error()));

        bool anyStopped = false;
        for (core::platform::ProcessId const processPid: _currentProcessGroupPids)
        {
            auto const waitResult = _processManager.wait(processPid, WaitFlag::Untraced);
            if (!waitResult.has_value())
            {
                error("Failed to wait for process {}: {}", processPid, toString(waitResult.error()));
                continue;
            }

            _exitCode = waitResult->exitCode;
            recordForegroundWait(*waitResult, waitResult->exitCode);
            if (waitResult->stopped)
            {
                anyStopped = true;
                debugLog()()("child process {} stopped\n", processPid);
            }
            else if (waitResult->signaled)
            {
                debugLog()()("child process {} exited with signal {}\n", processPid, waitResult->signal);
            }
            else
            {
                debugLog()()("child process {} exited with code {}\n", processPid, int { _exitCode });
            }
        }

        // Restore shell's terminal control
        auto const restoreFgResult = _processManager.setForegroundPgrp(_tty.inputFd(), _shellPgid);
        if (!restoreFgResult)
            debugLog()()("Failed to restore shell foreground: {}", toString(restoreFgResult.error()));

        // If any process was stopped, add the whole pipeline to job table
        if (anyStopped)
        {
            (void) addJob(pgid, _currentProcessGroupPids, command);
            // Mark the job as stopped
            WaitResult stoppedResult { .exitCode = 0, .stopped = true };
            jobTable.updateJobState(_currentProcessGroupPids.front(), stoppedResult);
            _tty.writeToStdout(
                std::format("\n[{}]+  Stopped                 {}\n", jobTable.getCurrentJob()->id, command));
        }

        _pipelineCommands.clear();
#else
        for (core::platform::ProcessId const processPid: _currentProcessGroupPids)
        {
            auto const waitResult = _processManager.wait(processPid);
            if (!waitResult.has_value())
            {
                error("Failed to wait for process {}: {}", processPid, toString(waitResult.error()));
                continue;
            }

            _exitCode = waitResult->exitCode;
            recordForegroundWait(*waitResult, waitResult->exitCode);
            if (waitResult->signaled)
                debugLog()()("child process {} exited with signal {}\n", processPid, waitResult->signal);
            else
                debugLog()()("child process {} exited with code {}\n", processPid, int { _exitCode });
        }
#endif
        _currentProcessGroupPids.clear();
        _programsWithoutReader = 0;
        _leftPid = std::nullopt;
        _rightPid = std::nullopt;
        if (!spawnResult.has_value())
            _exitCode = EXIT_FAILURE;
    }

    context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
}

} // namespace endo
