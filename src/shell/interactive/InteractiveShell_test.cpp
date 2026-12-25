// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/interactive/InteractiveShell.hpp>

#include <core/Clock.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace endo;
using namespace endo::interactive;
using namespace std::chrono_literals;

namespace
{

/// What happens, in its order.
using Events = std::vector<std::string>;

/// Notes the titles, the marks of commands and all plain text.
class NotingTTY final: public TTY
{
  public:
    explicit NotingTTY(Events& events): _events { &events } {}

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override
    {
        return core::platform::InvalidHandle;
    }

    [[nodiscard]] bool isTerminal() const noexcept override { return true; }

    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override { return TerminalSize {}; }

    void setRawMode() override {}

    void restoreMode() override {}

    void setEchoEnabled(bool /*enabled*/) override {}

    [[nodiscard]] std::optional<char> readCharWithTimeout(std::chrono::milliseconds /*timeout*/) override
    {
        return std::nullopt;
    }

    bool isGone = false; ///< Whether each write fails, as RealTTY reports it.

    void writeToStdout(std::string_view text) const override
    {
        if (isGone)
            throw std::runtime_error { "write: Input/output error" };
        constexpr auto Title = std::string_view { "\033]2;" };
        constexpr auto Finished = std::string_view { "\033]133;D" };
        if (text.starts_with(Title))
            _events->push_back(
                std::format("title {}", text.substr(Title.size(), text.rfind('\033') - Title.size())));
        else if (text.starts_with("\033]133;C"))
            _events->emplace_back("started");
        else if (text.starts_with(Finished))
            _events->push_back(std::format("finished{}", text.substr(Finished.size(), 2)));
        else if (!text.starts_with('\033'))
            _events->emplace_back(text);
    }

    void writeToStderr(std::string_view /*text*/) const override {}

    [[nodiscard]] bool isStderrTerminal() const noexcept override { return true; }

    void writeToStdin(std::string_view /*text*/) const override {}

  private:
    Events* _events; ///< Never null.
};

/// Gives out what a test has prepared.
class PreparedInput final: public InputLine
{
  public:
    explicit PreparedInput(Events& events): _events { &events } {}

    std::optional<core::tui::ColorScheme> newScheme; ///< What the terminal has become.
    std::vector<Input> inputs;                       ///< Then the user leaves.
    std::vector<PromptLook> looks;                   ///< What the prompts have shown.

    void takeTerminal() override { _events->emplace_back("take"); }

    void dropTypedAhead() override { _events->emplace_back("drop"); }

    void forgetReadKeys() override { _events->emplace_back("forget"); }

    void giveTerminal() override { _events->emplace_back("give"); }

    void withInterrupt(std::function<void()> const& run) override
    {
        _events->emplace_back("Ctrl-C on");
        run();
        _events->emplace_back("Ctrl-C off");
    }

    void print(std::vector<std::string> const& lines) override
    {
        _events->insert(_events->end(), lines.begin(), lines.end());
    }

    void draw(PromptLook const& look) override
    {
        looks.push_back(look);
        _events->emplace_back("prompt");
    }

    [[nodiscard]] Input read(InputListener& listener) override
    {
        if (newScheme)
            CHECK(listener.colorSchemeChanged(*newScheme).name == "light");
        for (auto const& news: listener.takeNews())
            _events->push_back("above the prompt: " + news);
        auto const index = looks.size() - 1;
        return index < inputs.size() ? inputs[index] : Input { EndOfInput {} };
    }

    void remember(std::string const& line) override { _events->push_back("remember " + line); }

  private:
    Events* _events; ///< Never null.
};

/// Runs what a test has prepared for each line.
class PreparedSession final: public ShellSession
{
  public:
    PreparedSession(Events& events, core::ManualClock& clock): _events { &events }, _clock { &clock } {}

    std::optional<int> startExit;                           ///< What start() returns.
    std::map<std::string, LineResult, std::less<>> results; ///< By the lines; others succeed.
    std::vector<std::vector<std::string>> news;             ///< For each question.
    std::string lineThatLosesTheTerminal;                   ///< While it runs, the terminal goes away.
    int refusals = 0;                                       ///< How often the user cannot leave with Ctrl-D.
    bool isLostWhileLooking = false;                        ///< It goes away in a function of the prompt.
    std::optional<TerminalState> ended;                     ///< What end() was told.

    [[nodiscard]] std::optional<int> start() override
    {
        _events->emplace_back("start");
        return startExit;
    }

    [[nodiscard]] PromptLook look() override
    {
        _events->emplace_back("look");
        if (isLostWhileLooking)
            _terminal = TerminalState::Gone;
        return { .directory = "/home",
                 .lastExitCode = _lastExitCode,
                 .texts = { { "Prompt.indicator", "> " } } };
    }

    [[nodiscard]] std::vector<std::string> takeNews() override
    {
        return _questions < news.size() ? news[_questions++] : std::vector<std::string> {};
    }

    void expectLine() override { _events->emplace_back("expect"); }

    void interruptLine() override
    {
        _events->emplace_back("interrupt");
        _lastExitCode = 130;
    }

    [[nodiscard]] Leaving askToLeave() override
    {
        _events->emplace_back("ask");
        return refusals-- > 0 ? Leaving::Refused : Leaving::Allowed;
    }

    [[nodiscard]] LineResult run(std::string const& line) override
    {
        _events->push_back("run " + line);
        _clock->advance(1500ms);
        if (line == lineThatLosesTheTerminal)
            _terminal = TerminalState::Gone;
        auto const found = results.find(line);
        auto const result = found != results.end() ? found->second : LineResult {};
        _lastExitCode = result.outcome.status;
        return result;
    }

    PromptConfig setColorScheme(core::tui::ColorScheme scheme) override
    {
        newScheme = scheme;
        auto config = PromptConfig {};
        config.name = "light";
        return config;
    }

    std::optional<core::tui::ColorScheme> newScheme; ///< What it was told.

    [[nodiscard]] TerminalState terminal() const override { return _terminal; }

    void end(TerminalState terminal) override
    {
        _events->emplace_back("end");
        ended = terminal;
    }

  private:
    Events* _events;           ///< Never null.
    core::ManualClock* _clock; ///< Never null.
    TerminalState _terminal = TerminalState::Present;
    int _lastExitCode = 0;
    std::size_t _questions = 0;
};

/// Notes that it runs.
class NotingAgent final: public AgentMode
{
  public:
    explicit NotingAgent(Events& events): _events { &events } {}

    void run() override { _events->emplace_back("agent"); }

  private:
    Events* _events; ///< Never null.
};

struct Fixture
{
    Events events;
    core::ManualClock clock;
    NotingTTY tty { events };
    PreparedInput input { events };
    PreparedSession session { events, clock };
    core::platform::testing::TestProcessEnvironment environment;
    std::uint64_t lastId = 0;
    ShellIntegration integration { tty, environment, ShellIntegration::Identity {}, [this] {
                                      return ++lastId;
                                  } };
    InteractiveShell shell {
        { .input = input, .session = session, .integration = integration, .tty = tty, .clock = clock }
    };

    Fixture() { integration.setInteractive(true); }
};

} // namespace

TEST_CASE("InteractiveShell.order")
{
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "ls" }, AbandonedLine {} };
    fixture.session.results = {
        { "ls", { .outcome = { .status = 2, .signal = std::nullopt }, .memory = LineMemory::Kept } },
    };
    // Before the first prompt, and while it stands.
    fixture.session.news = { { "job 1 has ended" }, { "job 2 has ended" } };

    CHECK(fixture.shell.run().exitCode == 0);
    CHECK(fixture.events == Events { "start",       "take",        "job 1 has ended",
                                     "Ctrl-C on",   "look",        "Ctrl-C off",
                                     "title /home", "prompt",      "above the prompt: job 2 has ended",
                                     "expect",      "give",        "title ls",
                                     "started",     "run ls",      "finished;2",
                                     "remember ls", "take",        "Ctrl-C on",
                                     "look",        "Ctrl-C off",  "title /home",
                                     "prompt",      "Ctrl-C on",   "look",
                                     "Ctrl-C off",  "title /home", "prompt",
                                     "give",        "ask",         "end" });
    CHECK(fixture.session.ended == TerminalState::Present);

    // The prompt shows how the line before it ended, also after one that was given up.
    auto const& looks = fixture.input.looks;
    REQUIRE(looks.size() == 3);
    CHECK(looks[0].lastExitCode == 0);
    CHECK(looks[0].lastDuration == 0ms);
    CHECK(looks[0].texts.at("Prompt.indicator") == "> ");
    CHECK(looks[1].lastExitCode == 2);
    CHECK(looks[1].lastDuration == 1500ms);
    CHECK(looks[2].lastExitCode == 2);
    CHECK(looks[2].lastDuration == 1500ms);
}

TEST_CASE("InteractiveShell.agent")
{
    {
        // It has the terminal as the prompt has it, and a new prompt follows.
        auto fixture = Fixture {};
        auto agent = NotingAgent { fixture.events };
        fixture.input.inputs = { AgentRequested {} };
        auto shell = InteractiveShell { { .input = fixture.input,
                                          .session = fixture.session,
                                          .integration = fixture.integration,
                                          .tty = fixture.tty,
                                          .clock = fixture.clock,
                                          .agent = &agent } };
        CHECK(shell.run().exitCode == 0);
        auto const found = std::ranges::find(fixture.events, "agent");
        REQUIRE(found != fixture.events.end());
        CHECK(*std::prev(found) == "prompt");
        CHECK(std::ranges::count(fixture.events, "prompt") == 2);
        CHECK(std::ranges::count(fixture.events, "give") == 1);
    }
    // Without one, nothing happens.
    auto fixture = Fixture {};
    fixture.input.inputs = { AgentRequested {} };
    CHECK(fixture.shell.run().exitCode == 0);
    CHECK(std::ranges::count(fixture.events, "prompt") == 2);
}

TEST_CASE("InteractiveShell.interrupted_line")
{
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "ls" }, InterruptedLine {}, EnteredLine { "pwd" } };
    CHECK(fixture.shell.run().exitCode == 0);
    // It does not run, and nobody remembers it.
    CHECK(std::ranges::count(fixture.events, "interrupt") == 1);
    CHECK(std::ranges::count(fixture.events, "started") == 2);
    auto const& looks = fixture.input.looks;
    REQUIRE(looks.size() == 4);
    CHECK(looks[1].lastDuration == 1500ms);
    CHECK(looks[2].lastExitCode == 130);
    CHECK(looks[2].lastDuration == 0ms);
    CHECK(looks[3].lastExitCode == 0);
}

TEST_CASE("InteractiveShell.refused_line")
{
    // What has arrived already can be the rest of it. Behind a line that ran, it is the next one.
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "cat <<" }, EnteredLine { "ls" } };
    fixture.session.results = {
        { "cat <<", { .outcome = { .status = 1, .signal = std::nullopt }, .fitness = LineFitness::Refused } },
    };
    CHECK(fixture.shell.run().exitCode == 0);
    CHECK(std::ranges::count(fixture.events, "drop") == 1);
    auto const drop = std::ranges::find(fixture.events, "drop");
    REQUIRE(drop != fixture.events.begin());
    CHECK(*std::prev(drop) == "take");
    CHECK(std::ranges::find(fixture.events, "run ls") > drop);
}

TEST_CASE("InteractiveShell.line_ended_by_a_key")
{
    // Only what was typed before the key is forgotten, so that happens before anything else is read.
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "sleep 9" }, EnteredLine { "ls" } };
    fixture.session.results = {
        { "sleep 9", { .outcome = { .status = 130, .signal = std::nullopt }, .ending = LineEnding::ByKey } },
    };
    CHECK(fixture.shell.run().exitCode == 0);
    CHECK(std::ranges::count(fixture.events, "forget") == 1);
    auto const forget = std::ranges::find(fixture.events, "forget");
    REQUIRE(forget != fixture.events.end());
    CHECK(*std::next(forget) == "take");
}

TEST_CASE("InteractiveShell.exit")
{
    auto fixture = Fixture {};
    // A line that begins with a blank is forgotten.
    fixture.input.inputs = { EnteredLine { " exit 3" }, EnteredLine { "never" } };
    fixture.input.newScheme = core::tui::ColorScheme::Light;
    fixture.session.results = { { " exit 3",
                                  { .outcome = { .status = 3, .signal = std::nullopt }, .shellExit = 3 } } };
    CHECK(fixture.shell.run() == ShellEnd { .exitCode = 3, .terminal = TerminalState::Present });
    REQUIRE(fixture.events.size() > 3);
    CHECK(Events { fixture.events.end() - 3, fixture.events.end() }
          == Events { "run  exit 3", "finished;3", "end" });
    CHECK(fixture.input.looks.size() == 1);
    CHECK(fixture.session.ended == TerminalState::Present);
    CHECK(fixture.session.newScheme == core::tui::ColorScheme::Light);
}

TEST_CASE("InteractiveShell.refused_to_leave")
{
    auto fixture = Fixture {};
    fixture.session.refusals = 1;
    CHECK(fixture.shell.run() == ShellEnd { .exitCode = 0, .terminal = TerminalState::Present });
    CHECK(fixture.events
          == Events { "start",
                      "take",
                      "Ctrl-C on",
                      "look",
                      "Ctrl-C off",
                      "title /home",
                      "prompt",
                      "give",
                      "ask",
                      "take",
                      "Ctrl-C on",
                      "look",
                      "Ctrl-C off",
                      "title /home",
                      "prompt",
                      "give",
                      "ask",
                      "end" });
}

TEST_CASE("InteractiveShell.exit_at_the_start")
{
    auto fixture = Fixture {};
    fixture.session.startExit = 4;
    CHECK(fixture.shell.run().exitCode == 4);
    CHECK(fixture.events == Events { "start", "end" });
}

TEST_CASE("InteractiveShell.terminal_goes_away")
{
    constexpr auto Gone = ShellEnd { .exitCode = 0, .terminal = TerminalState::Gone };
    auto fixture = Fixture {};
    SECTION("at the prompt")
    {
        fixture.input.inputs = { TerminalIsGone {}, EnteredLine { "never" } };
        CHECK(fixture.shell.run() == Gone);
        CHECK(Events { fixture.events.end() - 2, fixture.events.end() } == Events { "prompt", "end" });
    }
    SECTION("before anybody has noticed")
    {
        fixture.tty.isGone = true;
        fixture.input.inputs = { EnteredLine { "a" }, TerminalIsGone {} };
        CHECK(fixture.shell.run() == Gone);
        CHECK(std::ranges::contains(fixture.events, "run a"));
    }
    SECTION("while a line runs")
    {
        fixture.input.inputs = { EnteredLine { "exit 3" }, EnteredLine { "never" } };
        fixture.session.lineThatLosesTheTerminal = "exit 3";
        fixture.session.results = {
            { "exit 3", { .outcome = { .status = 3, .signal = std::nullopt }, .shellExit = 3 } }
        };
        CHECK(fixture.shell.run() == Gone);
        // Nothing is written to it any more.
        CHECK(Events { fixture.events.end() - 2, fixture.events.end() } == Events { "run exit 3", "end" });
    }
    SECTION("in a function of the prompt")
    {
        fixture.session.isLostWhileLooking = true;
        CHECK(fixture.shell.run() == Gone);
        CHECK(fixture.events == Events { "start", "take", "Ctrl-C on", "look", "Ctrl-C off", "end" });
    }
    CHECK(fixture.session.ended == TerminalState::Gone);
}

TEST_CASE("InteractiveShell.title_steers_nothing")
{
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "echo \u201Ca\u201D\n\tb\033]0;evil\007" } };
    CHECK(fixture.shell.run().exitCode == 0);
    CHECK(std::ranges::contains(fixture.events, "title echo \u201Ca\u201D  b\uFFFD]0;evil\uFFFD"));
}
