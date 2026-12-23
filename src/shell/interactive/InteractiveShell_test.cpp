// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/interactive/InteractiveShell.hpp>

#include <core/Clock.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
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

    void writeToStdout(std::string_view text) const override
    {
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

    std::vector<Input> inputs;     ///< Then the user leaves.
    std::vector<PromptLook> looks; ///< What the prompts have shown.

    [[nodiscard]] Input read(PromptLook const& look, InputListener& listener) override
    {
        looks.push_back(look);
        _events->emplace_back("prompt");
        listener.promptIsDrawn();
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
    bool isLostWhileLooking = false;                        ///< It goes away in a function of the prompt.
    std::optional<TerminalState> ended;                     ///< What end() was told.

    [[nodiscard]] std::optional<int> start() override
    {
        _events->emplace_back("start");
        return startExit;
    }

    [[nodiscard]] PromptLook look() override
    {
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
    fixture.input.inputs = { EnteredLine { "ls" }, AbandonedLine {}, EnteredLine { " secret" } };
    fixture.session.results = {
        { "ls", { .outcome = { .status = 2, .signal = std::nullopt }, .memory = LineMemory::Kept } },
        { " secret", { .outcome = { .status = 0, .signal = std::nullopt } } },
    };
    // Before the first prompt, and while it stands.
    fixture.session.news = { { "[1]+ Done\tsleep 1" }, { "[2]+ Done\tsleep 2" } };

    CHECK(fixture.shell.run() == 0);
    CHECK(fixture.events
          == Events { "start",
                      "[1]+ Done\tsleep 1\n",
                      "title /home",
                      "prompt",
                      "above the prompt: [2]+ Done\tsleep 2",
                      "title ls",
                      "started",
                      "run ls",
                      "finished;2",
                      "remember ls",
                      "title /home",
                      "prompt",
                      "title /home",
                      "prompt",
                      "title  secret",
                      "started",
                      "run  secret",
                      "finished;0",
                      "title /home",
                      "prompt",
                      "end" });
    CHECK(fixture.session.ended == TerminalState::Present);

    // The prompt shows how the line before it ended, also after one that was given up.
    auto const& looks = fixture.input.looks;
    REQUIRE(looks.size() == 4);
    CHECK(looks[0].lastExitCode == 0);
    CHECK(looks[0].lastDuration == 0ms);
    CHECK(looks[0].texts.at("Prompt.indicator") == "> ");
    CHECK(looks[1].lastExitCode == 2);
    CHECK(looks[1].lastDuration == 1500ms);
    CHECK(looks[2].lastExitCode == 2);
    CHECK(looks[2].lastDuration == 1500ms);
    CHECK(looks[3].lastExitCode == 0);
}

TEST_CASE("InteractiveShell.exit")
{
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "exit 3" }, EnteredLine { "never" } };
    fixture.session.results = { { "exit 3",
                                  { .outcome = { .status = 3, .signal = std::nullopt }, .shellExit = 3 } } };
    CHECK(fixture.shell.run() == 3);
    CHECK(fixture.events.back() == "end");
    CHECK(fixture.input.looks.size() == 1);
    CHECK(fixture.session.ended == TerminalState::Present);
}

TEST_CASE("InteractiveShell.exit_at_the_start")
{
    auto fixture = Fixture {};
    fixture.session.startExit = 4;
    CHECK(fixture.shell.run() == 4);
    CHECK(fixture.events == Events { "start", "end" });
}

TEST_CASE("InteractiveShell.terminal_goes_away")
{
    auto fixture = Fixture {};
    SECTION("at the prompt")
    {
        fixture.input.inputs = { TerminalIsGone {}, EnteredLine { "never" } };
        CHECK(fixture.shell.run() == 0);
        CHECK(fixture.events == Events { "start", "title /home", "prompt", "end" });
    }
    SECTION("while a line runs")
    {
        fixture.input.inputs = { EnteredLine { "exit 3" }, EnteredLine { "never" } };
        fixture.session.lineThatLosesTheTerminal = "exit 3";
        fixture.session.results = {
            { "exit 3", { .outcome = { .status = 3, .signal = std::nullopt }, .shellExit = 3 } }
        };
        CHECK(fixture.shell.run() == 0);
        // Nothing is written to it any more.
        CHECK(fixture.events
              == Events { "start", "title /home", "prompt", "title exit 3", "started", "run exit 3", "end" });
    }
    SECTION("in a function of the prompt")
    {
        fixture.session.isLostWhileLooking = true;
        CHECK(fixture.shell.run() == 0);
        CHECK(fixture.events == Events { "start", "end" });
    }
    CHECK(fixture.session.ended == TerminalState::Gone);
}

TEST_CASE("InteractiveShell.title_steers_nothing")
{
    auto fixture = Fixture {};
    fixture.input.inputs = { EnteredLine { "echo \u201Ca\u201D\n\tb\033]0;evil\007" } };
    CHECK(fixture.shell.run() == 0);
    CHECK(fixture.events[3] == "title echo \u201Ca\u201D  b\uFFFD]0;evil\uFFFD");
}
