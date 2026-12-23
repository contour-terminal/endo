// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include <commands/InlineArgParser.hpp>
#include <commands/Jobs.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/SourceEnvironment.hpp>
#include <commands/Table.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    using Arguments = std::span<std::string const>;

    constexpr auto WrongUsage = std::int64_t { 2 };
    constexpr auto NotAvailable = std::int64_t { 126 };

    /// How many arguments a command takes.
    struct Count
    {
        std::size_t least = 0;
        std::size_t most = std::numeric_limits<std::size_t>::max();
    };

    /// A command of the prompt.
    struct Row
    {
        CommandDescription description;
        Count count;
        PipelineResult (*run)(Row const&, Arguments, Services&, OutputPlace);
    };

    CommandError failure(Row const& row, std::int64_t code, std::string_view why)
    {
        return CommandError { .code = code, .message = std::format("{}: {}", row.description.name, why) };
    }

    CommandError wrongUsage(Row const& row, std::string_view why)
    {
        return failure(row, WrongUsage, std::format("{}; usage: {}", why, row.description.usageLine));
    }

    /// How a job answers to Ctrl-C.
    InterruptSource interruptsOf(Services const& services)
    {
        return { .take = services.takeInterrupt, .note = services.noteInterrupt };
    }

    /// Reads the number of a job, `1` or `%1`.
    std::optional<int> jobNumber(std::string_view text)
    {
        if (text.starts_with('%'))
            text.remove_prefix(1);
        return parseNumber(text);
    }

    /// The job as `jobs` and `bg` name it, without a line end.
    std::string titleOf(JobInfo const& job)
    {
        constexpr auto Marks = std::array { ' ', '+', '-' }; // In the order of JobMark.
        return std::format("[{}]{} ", job.number, Marks.at(std::to_underlying(job.mark)));
    }

    PipelineResult runJobs(Row const& /*row*/,
                           Arguments /*arguments*/,
                           Services& services,
                           OutputPlace /*place*/)
    {
        auto const* const jobs = services.jobs != nullptr ? services.jobs : services.listedJobs;
        auto text = std::string {};
        if (jobs != nullptr)
            for (auto const& job: jobs->list())
                text += describeJob(job) + '\n';
        return text;
    }

    /// The jobs that the arguments name, or what is wrong.
    std::expected<std::vector<int>, CommandError> jobsIn(Row const& row,
                                                         Arguments arguments,
                                                         Services const& services)
    {
        if (services.jobs == nullptr)
            return std::unexpected(failure(row, NotAvailable, "there is no job control here"));
        auto numbers = std::vector<int> {};
        for (auto const& argument: arguments)
        {
            auto const number = jobNumber(argument);
            if (!number)
                return std::unexpected(
                    wrongUsage(row, std::format("'{}' is not the number of a job", argument)));
            numbers.push_back(*number);
        }
        return numbers;
    }

    std::optional<int> firstOf(std::vector<int> const& numbers)
    {
        return numbers.empty() ? std::nullopt : std::optional { numbers.front() };
    }

    PipelineResult runFg(Row const& row, Arguments arguments, Services& services, OutputPlace /*place*/)
    {
        auto const numbers = jobsIn(row, arguments, services);
        if (!numbers)
            return numbers.error();
        auto const number = firstOf(*numbers);
        // The job can write at once, so its name comes first.
        for (auto const& job: services.jobs->list())
            if (number ? job.number == *number : job.mark == JobMark::Current)
                static_cast<void>(platform::writeAll(services.standard.output, job.text + "\n"));
        return services.jobs->continueInForeground(number, interruptsOf(services));
    }

    PipelineResult runBg(Row const& row, Arguments arguments, Services& services, OutputPlace /*place*/)
    {
        auto const numbers = jobsIn(row, arguments, services);
        if (!numbers)
            return numbers.error();
        auto const job = services.jobs->continueInBackground(firstOf(*numbers));
        if (!job)
            return job.error();
        // The text can end with the `&` that the user wrote.
        return std::format("{}{}{}\n", titleOf(*job), job->text, job->text.ends_with('&') ? "" : " &");
    }

    PipelineResult runWait(Row const& row, Arguments arguments, Services& services, OutputPlace /*place*/)
    {
        auto const numbers = jobsIn(row, arguments, services);
        if (!numbers)
            return numbers.error();
        if (numbers->empty())
            return services.jobs->waitForAll(interruptsOf(services));
        auto last = PipelineResult {};
        auto missing = std::optional<PipelineResult> {};
        for (auto const number: *numbers)
        {
            auto const exists = std::ranges::contains(services.jobs->list(), number, &JobInfo::number);
            auto result = services.jobs->wait(number, interruptsOf(services));
            if (std::holds_alternative<Stopped>(result) || std::holds_alternative<Abandoned>(result))
                return result;
            // One that does not exist keeps nobody from waiting for the others, but is not passed over.
            if (exists)
                last = std::move(result);
            else if (!missing)
                missing = std::move(result);
        }
        return missing ? *std::move(missing) : last;
    }

    /// The error of a command that would change the shell where it must not.
    CommandError noPrompt(Row const& row)
    {
        return failure(row, NotAvailable, "only the prompt has this command");
    }

    PipelineResult runUnset(Row const& row, Arguments arguments, Services& services, OutputPlace /*place*/)
    {
        if (services.promptCommands == nullptr)
            return noPrompt(row);
        for (auto const& name: arguments)
            if (auto const taken = services.environment.unset(name); !taken)
                return failure(row, 1, std::format("cannot unset '{}'", name));
        return std::string {};
    }

    PipelineResult runSetUserVar(Row const& row,
                                 Arguments arguments,
                                 Services& services,
                                 OutputPlace /*place*/)
    {
        // `=` ends the name in the sequence for the terminal, and control bytes would end that.
        constexpr auto NameCharacters =
            std::string_view { "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-" };
        if (services.promptCommands == nullptr && !services.setUserVariable)
            return noPrompt(row);
        auto const& name = arguments[0];
        if (name.empty() || name.find_first_not_of(NameCharacters) != std::string::npos)
            return wrongUsage(row, "a NAME has only letters, digits, '_', '.' and '-', and at least one");
        if (services.promptCommands != nullptr)
            services.promptCommands->setUserVariable(name, arguments[1]);
        else
            services.setUserVariable(name, arguments[1]);
        return std::string {};
    }

    PipelineResult runSourceEnv(Row const& row,
                                Arguments arguments,
                                Services& services,
                                OutputPlace /*place*/)
    {
        return services.promptCommands == nullptr ? noPrompt(row) : takeEnvironmentOf(arguments, services);
    }

    template <PromptRequest Request>
    PipelineResult askShell(Row const& row, Arguments arguments, Services& services, OutputPlace place)
    {
        if (services.promptCommands == nullptr)
            return noPrompt(row);
        auto text = services.promptCommands->run(Request, arguments, place);
        return text ? PipelineResult { *std::move(text) } : std::move(text).error();
    }

    /// Sorted by name.
    constexpr auto Rows = std::to_array<Row>({
        { .description = { .name = ".",
                           .briefDescription = "Run a file in the current shell.",
                           .usageLine = ". FILE",
                           .acceptsFileArgs = true },
          .count = { .least = 1, .most = 1 },
          .run = askShell<PromptRequest::Source> },
        { .description = { .name = "bg",
                           .briefDescription = "Let a stopped job go on in the background.",
                           .usageLine = "bg [JOB]",
                           .availability = Availability::StrictLanguage },
          .count = { .least = 0, .most = 1 },
          .run = runBg },
        { .description = { .name = "bind",
                           .briefDescription = "Show or change what keys do.",
                           .usageLine = "bind [OPTIONS] [KEY ACTION]",
                           .availability = Availability::StrictLanguage },
          .count = {},
          .run = askShell<PromptRequest::Bind> },
        { .description = { .name = "dirconfig",
                           .briefDescription = "Manage per-directory configuration.",
                           .usageLine = "dirconfig SUBCOMMAND [PATH]" },
          .count = {},
          .run = askShell<PromptRequest::DirectoryConfig> },
        { .description = { .name = "fg",
                           .briefDescription = "Bring a job to the foreground.",
                           .usageLine = "fg [JOB]",
                           .availability = Availability::StrictLanguage },
          .count = { .least = 0, .most = 1 },
          .run = runFg },
        { .description = { .name = "history",
                           .briefDescription = "Display or manage command history.",
                           .usageLine = "history [N | search PATTERN | clear]" },
          .count = {},
          .run = askShell<PromptRequest::History> },
        { .description = { .name = "jobs",
                           .briefDescription = "List the jobs of this shell.",
                           .usageLine = "jobs",
                           .availability = Availability::StrictLanguage },
          .count = { .least = 0, .most = 0 },
          .run = runJobs },
        { .description = { .name = "set-user-var",
                           .briefDescription =
                               "Publish a user variable to the terminal (OSC 1337 SetUserVar).",
                           .usageLine = "set-user-var NAME VALUE" },
          .count = { .least = 2, .most = 2 },
          .run = runSetUserVar },
        { .description = { .name = "source",
                           .briefDescription = "Run a file in the current shell.",
                           .usageLine = "source FILE",
                           .acceptsFileArgs = true },
          .count = { .least = 1, .most = 1 },
          .run = askShell<PromptRequest::Source> },
        { .description = { .name = "source-env",
                           .briefDescription = "Import environment from an external script.",
                           .usageLine = "source-env SCRIPT [ARGS...]",
                           .acceptsFileArgs = true },
          .count = { .least = 1 },
          .run = runSourceEnv },
        { .description = { .name = "unset",
                           .briefDescription = "Remove variables from the environment.",
                           .usageLine = "unset NAME...",
                           .availability = Availability::StrictLanguage },
          .count = { .least = 1 },
          .run = runUnset },
        { .description = { .name = "wait",
                           .briefDescription = "Wait for background jobs.",
                           .usageLine = "wait [JOB...]",
                           .availability = Availability::StrictLanguage },
          .count = {},
          .run = runWait },
    });

    constexpr auto Descriptions = [] {
        auto all = std::array<CommandDescription, Rows.size()> {};
        std::ranges::transform(Rows, all.begin(), &Row::description);
        return all;
    }();
    static_assert(std::ranges::is_sorted(Descriptions, {}, &CommandDescription::name));

    Row const* findRow(std::string_view name) noexcept
    {
        auto const rows = std::span { Rows };
        auto const row = std::ranges::find(rows, name, [](Row const& each) { return each.description.name; });
        return row != rows.end() ? &*row : nullptr;
    }
} // namespace

std::span<CommandDescription const> promptCommandTable() noexcept
{
    return Descriptions;
}

std::string describeJob(JobInfo const& job)
{
    constexpr auto States = std::array { "Running", "Stopped", "Done" }; // In the order of JobState.
    return std::format("{}{}{}\t{}",
                       titleOf(job),
                       States.at(std::to_underlying(job.state)),
                       job.error ? std::format(" ({})", job.error->code) : std::string {},
                       job.text);
}

bool isPromptCommand(std::string_view name) noexcept
{
    return findRow(name) != nullptr;
}

PipelineResult runPromptCommand(std::string_view name,
                                std::span<std::string const> arguments,
                                Services& services,
                                OutputPlace place)
{
    auto const& row = *findRow(name);
    if (arguments.size() < row.count.least)
        return wrongUsage(row, "too few arguments");
    if (arguments.size() > row.count.most)
        return wrongUsage(row, "too many arguments");
    return row.run(row, arguments, services, place);
}

} // namespace endo::commands
