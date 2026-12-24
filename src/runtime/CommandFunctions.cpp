// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <commands/DetachedStreams.hpp>
#include <commands/Endings.hpp>
#include <commands/Patterns.hpp>
#include <commands/Pipeline.hpp>
#include <commands/SystemText.hpp>
#include <commands/Words.hpp>
#include <isoline/api/Roots.hpp>
#include <runtime/CommandFunctions.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/SessionHost.hpp>
#include <typedtree/Tree.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };
    constexpr auto I64 = api::ValueType { .kind = api::ValueKind::I64 };

    using Outcome = std::expected<void, api::Abrupt>;

    /// The names of the host functions.
    constexpr auto RunCommandName = std::string_view { "run_command" };
    constexpr auto CommandTextName = std::string_view { "command_text" };

    /// The fields of `$cell` in runtime.wat.
    constexpr auto CellHead = uint32_t { 0 };
    constexpr auto CellTail = uint32_t { 1 };

    /// Why a pipeline cannot be put together.
    enum class OperandError : uint8_t
    {
        Mismatch,    ///< The operands are not those of the description: a defect of the compiler.
        OutOfMemory, ///< The store has no room for more handles.
    };

    OperandError operandError(api::RefError error)
    {
        return error == api::RefError::LimitExceeded ? OperandError::OutOfMemory : OperandError::Mismatch;
    }

    using TextOperand = std::expected<std::string, OperandError>;

    /// Reads the operands of a `command`, one after the other.
    class Operands
    {
      public:
        /// @param store The store of the program.
        /// @param array Holds the operands; must outlive this object.
        Operands(api::Store& store, api::Ref const& array) noexcept: _store { &store }, _array { &array } {}

        /// The next one, a `str`.
        [[nodiscard]] TextOperand text()
        {
            return next().and_then([&](api::Ref const& operand) { return textOf(operand); });
        }

        /// Appends the elements of the next one, a `list<str>`, to @p arguments.
        [[nodiscard]] std::expected<void, OperandError> appendTexts(
            std::vector<commands::Argument>& arguments, commands::ArgumentKind kind)
        {
            auto const list = next();
            if (!list)
                return std::unexpected { list.error() };
            if (list->kind == api::RefKind::Null)
                return {};
            // Only the handle of the next cell is kept, however long the list is.
            auto cell = _store->own(*list);
            while (cell)
            {
                auto const scope = api::RootScope { *_store };
                auto text =
                    field(cell->ref(), CellHead).and_then([&](api::Ref const& head) { return textOf(head); });
                if (!text)
                    return std::unexpected { text.error() };
                arguments.push_back({ .text = *std::move(text), .kind = kind });
                auto const tail = field(cell->ref(), CellTail);
                if (!tail)
                    return std::unexpected { tail.error() };
                if (tail->kind == api::RefKind::Null)
                    return {};
                cell = _store->own(*tail);
            }
            return std::unexpected { operandError(cell.error()) };
        }

        /// Whether all of them were read.
        [[nodiscard]] bool areAllRead() const { return _store->arrayLength(*_array) == _position; }

      private:
        /// The reference in @p value.
        [[nodiscard]] static std::expected<api::Ref, OperandError> asReference(
            std::expected<api::Value, api::RefError> const& value)
        {
            if (!value)
                return std::unexpected { operandError(value.error()) };
            auto const* const reference = std::get_if<api::Ref>(&*value);
            if (reference == nullptr)
                return std::unexpected { OperandError::Mismatch };
            return *reference;
        }

        [[nodiscard]] std::expected<api::Ref, OperandError> next()
        {
            return asReference(_store->arrayGet(*_array, _position++));
        }

        [[nodiscard]] std::expected<api::Ref, OperandError> field(api::Ref const& cell, uint32_t position)
        {
            return asReference(_store->structGet(cell, position));
        }

        [[nodiscard]] TextOperand textOf(api::Ref const& reference)
        {
            auto text = readText(*_store, reference);
            if (!text)
                return std::unexpected { OperandError::Mismatch };
            return *std::move(text);
        }

        api::Store* _store;     ///< Never null.
        api::Ref const* _array; ///< Never null.
        uint32_t _position = 0; ///< Of the next one.
    };

    commands::RedirectKind redirectKind(typedtree::RedirectKind kind)
    {
        switch (kind)
        {
            case typedtree::RedirectKind::Input: return commands::RedirectKind::Input;
            case typedtree::RedirectKind::Output: return commands::RedirectKind::Output;
            case typedtree::RedirectKind::AppendOutput: return commands::RedirectKind::AppendOutput;
            case typedtree::RedirectKind::Errors: return commands::RedirectKind::Errors;
            case typedtree::RedirectKind::AppendErrors: return commands::RedirectKind::AppendErrors;
            case typedtree::RedirectKind::ErrorsToOutput: return commands::RedirectKind::ErrorsToOutput;
            case typedtree::RedirectKind::OutputToErrors: return commands::RedirectKind::OutputToErrors;
        }
        std::unreachable();
    }

    /// What the texts of an argument of this form stand for.
    commands::ArgumentKind argumentKind(codegen::ArgumentForm form)
    {
        switch (form)
        {
            case codegen::ArgumentForm::Text:
            case codegen::ArgumentForm::Texts: return commands::ArgumentKind::Text;
            case codegen::ArgumentForm::Pattern: return commands::ArgumentKind::Pattern;
            case codegen::ArgumentForm::Data: return commands::ArgumentKind::Data;
            case codegen::ArgumentForm::DataTexts: return commands::ArgumentKind::Split;
        }
        std::unreachable();
    }

    /// Puts together a stage.
    std::expected<commands::Stage, OperandError> stageOf(codegen::StageDescription const& description,
                                                         Operands& operands)
    {
        auto stage = commands::Stage {};
        stage.kind = description.builtin ? commands::StageKind::Builtin : commands::StageKind::Program;
        auto name = description.builtin ? TextOperand { *description.builtin } : operands.text();
        if (!name)
            return std::unexpected { name.error() };
        stage.name = *std::move(name);

        for (auto const form: description.arguments)
        {
            if (form == codegen::ArgumentForm::Texts || form == codegen::ArgumentForm::DataTexts)
            {
                if (auto appended = operands.appendTexts(stage.arguments, argumentKind(form)); !appended)
                    return std::unexpected { appended.error() };
                continue;
            }
            auto text = operands.text();
            if (!text)
                return std::unexpected { text.error() };
            stage.arguments.push_back({ .text = *std::move(text), .kind = argumentKind(form) });
        }

        for (auto const kind: description.redirects)
        {
            // Some have no file.
            auto target = typedtree::hasTarget(kind) ? operands.text() : TextOperand {};
            if (!target)
                return std::unexpected { target.error() };
            stage.redirects.push_back({ .kind = redirectKind(kind), .target = *std::move(target) });
        }
        return stage;
    }

    /// Puts together what is constant in a `command` and its operands.
    std::expected<commands::Pipeline, OperandError> pipelineOf(codegen::CommandDescription const& description,
                                                               Operands& operands)
    {
        auto pipeline = commands::Pipeline {};
        pipeline.mode = description.mode == typedtree::CommandMode::Capture ? commands::OutputMode::Capture
                                                                            : commands::OutputMode::Print;
        if (description.placement == typedtree::CommandPlacement::Background)
            pipeline.placement = commands::Placement::Background;
        for (auto const& name: description.variables)
        {
            auto value = operands.text();
            if (!value)
                return std::unexpected { value.error() };
            pipeline.variables.emplace_back(name, *std::move(value));
        }
        if (description.input == codegen::InputSource::Operand)
        {
            auto input = operands.text();
            if (!input)
                return std::unexpected { input.error() };
            pipeline.input = *std::move(input);
        }
        for (auto const& stage: description.stages)
        {
            auto next = stageOf(stage, operands);
            if (!next)
                return std::unexpected { next.error() };
            pipeline.stages.push_back(*std::move(next));
        }
        if (!operands.areAllRead())
            return std::unexpected { OperandError::Mismatch };
        return pipeline;
    }

    /// Runs a pipeline by the rules for Ctrl-C.
    /// @param services The session's services, with those for commands.
    /// @param pipeline The pipeline.
    /// @param phase What the program is doing.
    /// @param answer Becomes StopAfterCleanup if the program is to stop after its cleanup, and Abandon if it
    ///               is to stop at once.
    commands::PipelineResult runPipeline(HostServices const& services,
                                         commands::Pipeline const& pipeline,
                                         InterruptPhase phase,
                                         InterruptAnswer& answer)
    {
        auto needed = services.commands.value();
        // A kept function takes all its programs with it when it ends.
        auto const isDetached = services.host.mode() == SessionHost::Mode::Detached;
        // Ctrl-C does not get to them on its own.
        auto const isApart = isDetached || needed.programGroup == commands::ProgramGroup::Own;
        needed.takeInterrupt = [&, isApart] {
            switch (services.interrupts.answerForCommand(phase))
            {
                case InterruptAnswer::GoOn: break;
                case InterruptAnswer::Cancel:
                    return isApart ? commands::Interrupt::End : commands::Interrupt::Noted;
                case InterruptAnswer::Abandon:
                    answer = InterruptAnswer::Abandon;
                    return isApart ? commands::Interrupt::End : commands::Interrupt::Abandon;
                case InterruptAnswer::StopAfterCleanup:
                    // The user was warned, and the command goes on.
                    services.interrupts.noteWritten(services.host.flush());
                    answer = InterruptAnswer::StopAfterCleanup;
                    break;
            }
            return commands::Interrupt::None;
        };
        if (!isDetached)
        {
            needed.readerIsGone = [&] {
                services.interrupts.noteWritten(platform::WriteResult::Closed);
            };
            return commands::run(pipeline, needed);
        }

        auto const streams = commands::DetachedStreams::open(needed.processes);
        if (!streams)
            return commands::CommandError { .code = commands::NotStarted,
                                            .message = std::format("cannot start the commands: {}",
                                                                   streams.error()) };
        needed.standard = (*streams)->handles();
        needed.terminal = {};
        // It is called whenever the prompt is drawn, so it may look at the shell but not change it.
        needed.listedJobs = std::exchange(needed.jobs, nullptr);
        needed.promptCommands = nullptr;
        needed.setUserVariable = {};
        needed.programGroup = commands::ProgramGroup::Own;
        auto result = commands::run(pipeline, needed);
        std::ignore = services.host.write(Stream::Error, (*streams)->finish());
        return result;
    }

    /// The host function `run_command`, which can throw std::bad_alloc.
    Outcome runCommand(HostServices const& services,
                       std::span<api::Value const> args,
                       std::span<api::Value> results)
    {
        if (!services.commands)
            return hostFailure(services, RunCommandName, "this session cannot run commands");
        auto const numberAt = [&](std::size_t position) {
            return static_cast<int32_t>(std::get<api::I32>(args[position]).bits);
        };
        auto const* const description = services.findCommand(numberAt(0), numberAt(1));
        if (description == nullptr)
            return hostFailure(services, RunCommandName, "there is no such command");
        auto operands = Operands { services.store, std::get<api::Ref>(args[2]) };
        auto const pipeline = pipelineOf(*description, operands);
        if (!pipeline)
        {
            if (pipeline.error() == OperandError::OutOfMemory)
                return outOfMemory();
            return hostFailure(services, RunCommandName, "the operands do not fit the command");
        }

        // The command writes to the same places.
        services.interrupts.noteWritten(services.host.flush());
        auto const phase = static_cast<InterruptPhase>(numberAt(3));
        auto answer = InterruptAnswer::GoOn;
        auto const result = runPipeline(services, *pipeline, phase, answer);
        // At once, since a program that runs one command after the other asks too rarely.
        if (answer == InterruptAnswer::GoOn)
            answer = services.interrupts.answerReader(phase);

        auto const finish = [&](uint32_t hasFailed, int64_t code, std::string_view text) -> Outcome {
            auto const array = newText(services.store, text);
            if (!array)
                return outOfMemory();
            results[0] = api::I32 { hasFailed };
            results[1] = api::I64 { static_cast<uint64_t>(code) };
            results[2] = *array;
            results[3] = api::I32 { std::to_underlying(answer) };
            return {};
        };
        return std::visit(core::Overloaded {
                              [&](std::string const& output) { return finish(0, 0, output); },
                              [&](commands::CommandError const& error) {
                                  services.spokenError = error.hasSpoken ? error.message : std::string {};
                                  return finish(1, error.code, error.message);
                              },
                              [&](commands::Stopped const&) {
                                  if (answer != InterruptAnswer::Abandon)
                                      answer = InterruptAnswer::Cancel;
                                  return finish(1, 0, {});
                              },
                              [&](commands::Abandoned const&) {
                                  answer = InterruptAnswer::Abandon;
                                  return finish(1, 0, {});
                              },
                              [&](commands::TooLarge const&) -> Outcome { return outOfMemory(); },
                          },
                          result);
    }

    /// Computes a built-in function of commands.
    /// @return Its result, in UTF-8; or why it cannot be computed.
    std::expected<std::string, std::string_view> compute(CommandFunction function,
                                                         std::string_view text,
                                                         std::optional<commands::Services> const& services)
    {
        switch (function)
        {
            case CommandFunction::Quote: return commands::quote(text);
            case CommandFunction::EndLine: return commands::endLine(text);
            case CommandFunction::Home:
                if (!services)
                    return std::unexpected { std::string_view { "this session cannot run commands" } };
                // Paths need not be UTF-8, but a `str` is.
                return commands::toValidUtf8(commands::home(text, services->environment, services->system));
        }
        return std::unexpected { std::string_view { "there is no such function" } };
    }

    /// The host function `command_text`, which can throw std::bad_alloc.
    Outcome computeText(HostServices const& services,
                        std::span<api::Value const> args,
                        std::span<api::Value> results)
    {
        auto const text = readText(services.store, std::get<api::Ref>(args[1]));
        if (!text)
            return hostFailure(services, CommandTextName, "the text is not an array of bytes");
        auto const function = static_cast<CommandFunction>(std::get<api::I32>(args[0]).bits);
        auto const result = compute(function, *text, services.commands);
        if (!result)
            return hostFailure(services, CommandTextName, result.error());
        auto const array = newText(services.store, *result);
        if (!array)
            return outOfMemory();
        results[0] = *array;
        return {};
    }
} // namespace

std::vector<HostFunction> commandFunctions()
{
    return {
        HostFunction {
            .name = std::string { RunCommandName },
            .type = api::FuncType { .params = { I32, I32, AnyArray, I32 },
                                    .results = { I32, I64, AnyArray, I32 } },
            .make = [](HostServices services) { return makeGuarded(RunCommandName, runCommand, services); },
        },
        HostFunction {
            .name = std::string { CommandTextName },
            .type = api::FuncType { .params = { I32, AnyArray }, .results = { AnyArray } },
            .make = [](HostServices services) { return makeGuarded(CommandTextName, computeText, services); },
        },
    };
}

} // namespace endo::runtime
