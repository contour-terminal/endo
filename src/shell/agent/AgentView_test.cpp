// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentTools.hpp>
#include <shell/agent/AgentView.hpp>
#include <shell/agent/ScriptedProvider.hpp>

#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/MockScreenSurface.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace endo;
using namespace std::chrono_literals;
using agentmode::AgentView;
using agentmode::testing::ScriptedProvider;

namespace
{

/// One model, as a test has written it.
class ScriptedModels final: public agentmode::Models
{
  public:
    explicit ScriptedModels(std::vector<agent::GenerateResult> answers): scripted { std::move(answers) } {}

    [[nodiscard]] agent::LlmProvider& model() noexcept override { return scripted; }

    [[nodiscard]] std::string provider() const override { return "scripted"; }

    [[nodiscard]] agent::ModelInfo info() const override { return scripted.modelInfo(); }

    [[nodiscard]] std::expected<void, std::string> choose(std::string_view /*provider*/,
                                                          std::string_view name) override
    {
        chosen = name;
        return {};
    }

    [[nodiscard]] agent::ThinkingMode thinking() const override { return agent::ThinkingMode::Off; }

    void changeThinking() override {}

    [[nodiscard]] http::HttpClient const& httpClient() const noexcept override { return _client; }

    ScriptedProvider scripted;
    std::string chosen;

  private:
    http::HttpClient _client;
};

/// Keeps all texts that were ever written, whether they are still visible or not.
class Paper final: public core::tui::MockTerminalOutput
{
  public:
    /// @param all Gets the texts; must outlive this object.
    explicit Paper(std::string& all): MockTerminalOutput { 100, 60 }, _all { &all } {}

    void writeText(std::string_view text, core::tui::Style const& style) override
    {
        *_all += text;
        MockTerminalOutput::writeText(text, style);
    }

    void writeRaw(std::string_view text) override
    {
        *_all += text;
        MockTerminalOutput::writeRaw(text);
    }

    void linefeed() override
    {
        *_all += '\n';
        MockTerminalOutput::linefeed();
    }

  private:
    std::string* _all; ///< Never null.
};

/// A user in front of an agent whose lines do not run, but are noted.
struct Fixture
{
    explicit Fixture(std::vector<agent::GenerateResult> script, agent::AgentConfig settings = {}):
        config { std::move(settings) }, models { std::move(script) }
    {
        conversations.moveTo(folder.path());
        permissions.setPromptCallback(worker.makePermissionCallback());
        session.setToolRegistry(&tools.registry());
        session.setPermissionManager(&permissions);
        worker.start();
        view = std::make_unique<AgentView>(AgentView::Parts { .surface = surface,
                                                              .session = session,
                                                              .worker = worker,
                                                              .answers = answers,
                                                              .permissions = permissions,
                                                              .tools = tools.registry(),
                                                              .models = models,
                                                              .conversations = conversations,
                                                              .config = config,
                                                              .folder = folder.path(),
                                                              .prepare = [this] { ++preparations; },
                                                              .clock = clock });
    }

    ~Fixture()
    {
        view.reset();
        worker.stop();
    }

    Fixture(Fixture const&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture const&) = delete;
    Fixture& operator=(Fixture&&) = delete;

    AgentView::Stay press(core::tui::KeyCode key) const
    {
        return view->handle(core::tui::KeyEvent { .key = key });
    }

    void type(std::string_view text) const
    {
        for (auto const each: text)
            CHECK(view->handle(core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>(each),
                                                     .modifiers = core::tui::Modifier::None,
                                                     .codepoint = static_cast<char32_t>(each) })
                  == AgentView::Stay::Yes);
    }

    void say(std::string_view text) const
    {
        type(text);
        press(core::tui::KeyCode::Enter);
    }

    /// Lets time go on until something is on the screen.
    /// @return Whether it came.
    bool sees(std::string_view text) const
    {
        auto const start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - start < 60s)
        {
            view->update();
            if (screen().contains(text))
                return true;
            std::this_thread::sleep_for(5ms);
        }
        UNSCOPED_INFO("on the screen: " << screen());
        return false;
    }

    /// Waits until a question about a permission takes an answer.
    bool isAsked()
    {
        auto const wasAsked = sees("Allow ");
        clock.advance(AgentView::AnswerDelay);
        return wasAsked;
    }

    /// @return All that was on the screen so far.
    [[nodiscard]] std::string const& screen() const noexcept { return written; }

    [[nodiscard]] std::vector<std::string> ran() const
    {
        auto const lock = std::scoped_lock { mutex };
        return lines;
    }

    core::testing::ScopedTempDir folder { "endo_agent_view" };
    core::ManualClock clock;
    std::string written;
    core::tui::MockScreenSurface surface { std::make_unique<Paper>(written) };
    agent::AgentConfig config;
    ScriptedModels models;
    agent::AgentSession session { models.model() };
    agentmode::Conversations conversations { session, models };
    core::platform::MessageQueue<agent::FromAgentMessage> answers;
    agent::PermissionManager permissions { config.permissions };
    agent::AgentWorker worker { session, answers };
    mutable std::mutex mutex;
    std::vector<std::string> lines;
    std::atomic<bool> isSlow = false; ///< Whether a line runs until it is cancelled.
    agentmode::AgentTools tools {
        { .provider = models.model(),
          .httpClient = models.httpClient(),
          .config = config,
          .runLine =
              [this, isCancelled = worker.makeCancelCheck()](std::string const& line,
                                                             std::chrono::milliseconds) {
                  {
                      auto const lock = std::scoped_lock { mutex };
                      lines.push_back(line);
                  }
                  while (isSlow && !isCancelled())
                      std::this_thread::sleep_for(1ms);
                  return agent::ShellExecResult { .output = "ran", .exitCode = 0, .timedOut = false };
              },
          .place = { .meaningOf = [](std::string_view) { return agent::NameMeaning::Command; },
                     .project = agent::ProjectFolder { "/nowhere/home/project", "/nowhere/home" } },
          .askUser = worker.makeAskUserCallback(),
          .isCancelled = worker.makeCancelCheck() }
    };
    int preparations = 0;
    std::unique_ptr<AgentView> view;
};

} // namespace

TEST_CASE("AgentView.answers", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::says("It is \x1b[2J blue.") } };
    CHECK(user.sees("scripted/none"));
    user.say("which color?");
    CHECK(user.preparations == 1);
    CHECK(user.sees("blue."));
    CHECK(user.screen().contains("which color?"));
    CHECK(user.sees("execute")); // The field is there again.
    CHECK(user.models.scripted.requests().size() == 1);
    // It is kept for the next time.
    CHECK(std::filesystem::exists(user.folder.path() / ".endo" / "agent-history.json"));
}

TEST_CASE("AgentView.escape_goes_back_to_the_shell", "[agent]")
{
    auto user = Fixture { {} };
    CHECK(user.press(core::tui::KeyCode::Escape) == AgentView::Stay::No);
}

TEST_CASE("AgentView.allows", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::runs("touch x"), ScriptedProvider::says("done") } };
    user.say("make it");
    REQUIRE(user.isAsked());
    CHECK(user.screen().contains("touch x"));
    CHECK(user.ran().empty());
    user.press(core::tui::KeyCode::Enter);
    CHECK(user.sees("done"));
    CHECK(user.ran() == std::vector<std::string> { "touch x" });
}

TEST_CASE("AgentView.refuses", "[agent]")
{
    using core::tui::KeyCode;
    for (auto const& keys: { std::vector { KeyCode::Down, KeyCode::Enter }, std::vector { KeyCode::Escape } })
    {
        auto user = Fixture { { ScriptedProvider::runs("touch x"), ScriptedProvider::says("a pity") } };
        user.say("make it");
        REQUIRE(user.isAsked());
        for (auto const key: keys)
            user.press(key);
        CHECK(user.sees("a pity"));
        CHECK(user.screen().contains("Refused"));
        CHECK(user.ran().empty());
    }
}

TEST_CASE("AgentView.an_early_key_allows_nothing", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::runs("touch x"), ScriptedProvider::says("a pity") } };
    user.say("make it");
    REQUIRE(user.sees("Allow "));
    user.press(core::tui::KeyCode::Enter);
    user.clock.advance(AgentView::AnswerDelay - 1ms);
    user.press(core::tui::KeyCode::Enter);
    std::this_thread::sleep_for(50ms);
    CHECK(user.ran().empty());
    user.press(core::tui::KeyCode::Escape);
    CHECK(user.sees("a pity"));
    CHECK(user.ran().empty());
}

TEST_CASE("AgentView.allows_from_now_on", "[agent]")
{
    {
        auto user = Fixture { { ScriptedProvider::runs("touch x"),
                                ScriptedProvider::runs("touch y"),
                                ScriptedProvider::says("done") } };
        user.say("make both");
        REQUIRE(user.isAsked());
        CHECK(user.screen().contains("always for this tool"));
        user.press(core::tui::KeyCode::Down);
        user.press(core::tui::KeyCode::Down);
        user.press(core::tui::KeyCode::Enter);
        CHECK(user.sees("done"));
        CHECK(user.ran() == std::vector<std::string> { "touch x", "touch y" });
    }
    // Not for what is destructive or unknown.
    for (auto const* const line: { "rm x", "no-such-program" })
    {
        auto user = Fixture { { ScriptedProvider::runs(line), ScriptedProvider::says("done") } };
        user.say("do it");
        REQUIRE(user.isAsked());
        CHECK_FALSE(user.screen().contains("always"));
        user.press(core::tui::KeyCode::Escape);
        CHECK(user.sees("done"));
        CHECK(user.ran().empty());
    }
}

TEST_CASE("AgentView.asks_about_files_out_of_the_project", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::uses("read_file", { { "path", "../../etc/key" } }),
                            ScriptedProvider::says("a pity") } };
    user.say("read it");
    REQUIRE(user.isAsked());
    CHECK(user.screen().contains("/nowhere/etc/key"));
    CHECK_FALSE(user.screen().contains("always"));
    user.press(core::tui::KeyCode::Escape);
    CHECK(user.sees("a pity"));
}

TEST_CASE("AgentView.shows_all_of_a_line_that_wants_to_hide", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::runs("echo hi\r\x1b[2K; touch x\n\n\nrm y"),
                            ScriptedProvider::says("done") } };
    user.say("do it");
    REQUIRE(user.isAsked());
    CHECK(user.screen().contains("touch x"));
    CHECK(user.screen().contains("rm y"));
    user.press(core::tui::KeyCode::Escape);
    CHECK(user.sees("done"));
}

TEST_CASE("AgentView.cancels", "[agent]")
{
    SECTION("while a line runs")
    {
        auto user = Fixture { { ScriptedProvider::runs("ls"), ScriptedProvider::says("done") } };
        user.isSlow = true;
        user.say("look");
        while (user.ran().empty())
            std::this_thread::sleep_for(1ms);
        CHECK(user.press(core::tui::KeyCode::Escape) == AgentView::Stay::Yes);
        CHECK(user.sees("Cancelled."));
        CHECK(user.models.scripted.requests().size() == 1);
    }
    SECTION("while a question is open")
    {
        auto user = Fixture { { ScriptedProvider::runs("touch x"), ScriptedProvider::says("done") } };
        user.say("make it");
        REQUIRE(user.isAsked());
        std::ignore = user.view->handle(core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('c'),
                                                              .modifiers = core::tui::Modifier::Ctrl,
                                                              .codepoint = U'c' });
        CHECK(user.sees("Cancelled."));
        CHECK(user.ran().empty());
        // The next message works again.
        user.say("again");
        CHECK(user.sees("done"));
    }
}

TEST_CASE("AgentView.keeps_what_is_typed_meanwhile", "[agent]")
{
    auto user = Fixture { { ScriptedProvider::runs("ls"), ScriptedProvider::says("done") } };
    user.isSlow = true;
    user.say("look");
    while (user.ran().empty())
        std::this_thread::sleep_for(1ms);
    user.type("more");
    // Enter does not send it: nobody has seen it.
    user.press(core::tui::KeyCode::Enter);
    user.isSlow = false;
    CHECK(user.sees("done"));
    CHECK(user.sees("more"));
    CHECK(user.models.scripted.requests().size() == 2);
}

TEST_CASE("AgentView.asks_what_the_agent_wants_to_know", "[agent]")
{
    auto user =
        Fixture { { ScriptedProvider::uses(
                        "ask_user", { { "question", "Which one?" }, { "options", { "left", "right" } } }),
                    ScriptedProvider::says("thanks") } };
    user.say("choose");
    REQUIRE(user.sees("Which one?"));
    user.press(core::tui::KeyCode::Down);
    user.press(core::tui::KeyCode::Enter);
    CHECK(user.sees("thanks"));
    CHECK(user.screen().contains("> right"));
}

TEST_CASE("AgentView.commands", "[agent]")
{
    auto user =
        Fixture { { ScriptedProvider::says("first answer"), ScriptedProvider::says("second answer") } };
    user.say("/nonsense");
    CHECK(user.sees("There is no command /nonsense"));
    user.say("/tools ");
    CHECK(user.sees("shell_execute"));

    user.say("a question");
    CHECK(user.sees("first answer"));
    user.say("/save ../outside");
    CHECK(user.sees("cannot be the name"));
    user.say("/save kept");
    CHECK(user.sees("saved as 'kept'"));
    user.say("/new ");
    CHECK(user.sees("This is a new one"));
    CHECK(user.session.history().messages().empty());
    user.say("/load kept ");
    CHECK(user.sees("'kept' goes on"));
    CHECK(user.conversations.questions() == std::vector<std::string> { "a question" });
    user.say("/model haiku ");
    CHECK(user.sees("Switched"));
    CHECK(user.models.chosen.contains("haiku"));
    // The worker goes on.
    user.say("another");
    CHECK(user.sees("second answer"));
}

TEST_CASE("AgentView.reports_errors", "[agent]")
{
    auto user = Fixture { {} };
    user.say("hello");
    CHECK(user.sees("the script has no more answers"));
}

TEST_CASE("Conversations.go_on_in_the_next_shell", "[agent]")
{
    auto const folder = core::testing::ScopedTempDir { "endo_agent_conversations" };
    auto models = ScriptedModels { { ScriptedProvider::says("yes") } };
    {
        auto session = agent::AgentSession { models.model() };
        auto conversations = agentmode::Conversations { session, models };
        conversations.moveTo(folder.path());
        CHECK(conversations.resume({}).empty());
        CHECK(conversations.questions().empty());
        REQUIRE(session.processMessage("is it kept?", {}).has_value());
        CHECK(conversations.keep().empty());
    }
    auto session = agent::AgentSession { models.model() };
    auto conversations = agentmode::Conversations { session, models };
    conversations.moveTo(folder.path());
    std::ignore = conversations.resume({});
    CHECK(conversations.questions() == std::vector<std::string> { "is it kept?" });
    std::ignore = conversations.forget();
    CHECK(session.history().messages().empty());
}
