// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>
#include <editor-protocol/TestHelpers.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <istream>
#include <mutex>
#include <optional>
#include <ostream>
#include <sstream>
#include <streambuf>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <dap/DapServer.hpp>
#include <dap/FakeProgram.hpp>

using namespace endo::dap;
using namespace endo::dap::testing;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
using nlohmann::json;

namespace
{

/// What one side writes, the other one reads, and waits for it.
class Wire final: public std::streambuf
{
  public:
    /// Nothing more is written.
    void close()
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _isClosed = true;
        }
        _changed.notify_all();
    }

  protected:
    int_type overflow(int_type character) override
    {
        auto const text = traits_type::to_char_type(character);
        return xsputn(&text, 1) == 1 ? character : traits_type::eof();
    }

    std::streamsize xsputn(char const* text, std::streamsize size) override
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _written.append(text, static_cast<std::size_t>(size));
        }
        _changed.notify_all();
        return size;
    }

    int_type underflow() override
    {
        auto lock = std::unique_lock { _mutex };
        // A test that waits for what never comes has to end, too.
        if (!_changed.wait_for(lock, 30s, [&] { return !_written.empty() || _isClosed; }) || _written.empty())
            return traits_type::eof();
        _reading = std::exchange(_written, {});
        setg(_reading.data(), _reading.data(), _reading.data() + _reading.size());
        return traits_type::to_int_type(_reading.front());
    }

  private:
    std::mutex _mutex;
    std::condition_variable _changed;
    std::string _written;
    std::string _reading; ///< Only for the side that reads.
    bool _isClosed = false;
};

/// An editor that talks to a server while the program runs.
class Editor
{
  public:
    explicit Editor(FakeProgram& program): _launcher { program }
    {
        _server = std::thread { [this] {
            auto input = std::istream { &_toServer };
            auto output = std::ostream { &_toEditor };
            DapServer { input, output, _launcher }.run();
            _toEditor.close();
        } };
    }

    ~Editor() { hangUp(); }

    Editor(Editor const&) = delete;
    Editor(Editor&&) = delete;
    Editor& operator=(Editor const&) = delete;
    Editor& operator=(Editor&&) = delete;

    /// Goes away without a word, and waits until the server has ended.
    void hangUp()
    {
        _toServer.close();
        if (_server.joinable())
            _server.join();
    }

    /// Asks for something.
    /// @return The answer. What came before it is kept in `events`.
    json ask(std::string const& command, json arguments = json::object())
    {
        auto const seq = ++_lastSeq;
        auto output = std::ostream { &_toServer };
        endo::editor_protocol::writeMessage(output,
                                            { { "seq", seq },
                                              { "type", "request" },
                                              { "command", command },
                                              { "arguments", std::move(arguments) } });
        auto answer = readUntil([](json const& message) { return message.at("type") == "response"; });
        CHECK(answer.at("request_seq") == seq);
        CHECK(answer.at("command") == command);
        return answer;
    }

    /// @return The body of the next event of that name; the ones before it are kept in `events`.
    json waitFor(std::string const& event)
    {
        auto const isIt = [&](json const& message) {
            return message.value("event", "") == event;
        };
        if (auto const known = std::ranges::find_if(events, isIt); known != events.end())
        {
            auto body = known->value("body", json {});
            events.erase(events.begin(), std::next(known));
            return body;
        }
        return readUntil(isIt).value("body", json {});
    }

    /// Goes through the start of a conversation.
    /// @param breakpoints The lines.
    void start(json launch = json::object(), std::vector<int> const& breakpoints = {})
    {
        REQUIRE(ask("initialize").at("success") == true);
        launch["program"] = File;
        auto const launched = ask("launch", std::move(launch));
        REQUIRE(launched.at("success") == true);
        waitFor("initialized");
        if (!breakpoints.empty())
            std::ignore = setBreakpoints(breakpoints);
        REQUIRE(ask("configurationDone").at("success") == true);
    }

    json setBreakpoints(std::vector<int> const& lines)
    {
        auto wanted = json::array();
        for (auto const line: lines)
            wanted.push_back({ { "line", line } });
        return ask("setBreakpoints", { { "source", { { "path", File } } }, { "breakpoints", wanted } })
            .at("body")
            .at("breakpoints");
    }

    /// @return All that is still to come, once the server has ended.
    std::vector<json> rest()
    {
        hangUp();
        auto all = std::exchange(events, {});
        while (auto message = endo::editor_protocol::readMessage(_input))
            all.push_back(*std::move(message));
        return all;
    }

    static constexpr auto File = "/project/a.endo";

    std::vector<json> events; ///< Those that nobody has waited for yet.

  private:
    json readUntil(std::function<bool(json const&)> const& isWanted)
    {
        while (true)
        {
            auto message = endo::editor_protocol::readMessage(_input);
            INFO((message ? std::string {} : message.error()));
            REQUIRE(message.has_value());
            if (isWanted(*message))
                return *std::move(message);
            events.push_back(*std::move(message));
        }
    }

    Wire _toServer;
    Wire _toEditor;
    std::istream _input { &_toEditor };
    FakeLauncher _launcher;
    int _lastSeq = 0;
    std::thread _server;
};

std::vector<std::string> namesOf(std::vector<json> const& messages)
{
    auto names = std::vector<std::string> {};
    for (auto const& message: messages)
        names.push_back(message.contains("event") ? message.at("event").get<std::string>()
                                                  : "answer to " + message.at("command").get<std::string>());
    return names;
}

FakeProgram threeLines()
{
    return { .lines = { { .output = "one\n" }, { .output = "two\n" }, { .output = "three\n" } },
             .end = {},
             .mistakes = {},
             .options = {} };
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("DapServer.runs_a_program_to_its_end", "[dap]")
{
    auto program = threeLines();
    program.lines[1].kind = endo::debugger::OutputKind::Errors;
    program.end = { .exitCode = 3, .message = "a.endo:3:1: check failed: overflow" };
    auto editor = Editor { program };
    editor.start({ { "args", { "x", "y z" } } });
    CHECK(program.options->arguments == Texts { "x", "y z" });
    CHECK(program.options->stopAtStart == endo::debugger::StopAtStart::No);

    CHECK(editor.waitFor("output") == json { { "category", "stdout" }, { "output", "one\n" } });
    CHECK(editor.waitFor("output") == json { { "category", "stderr" }, { "output", "two\n" } });
    CHECK(editor.waitFor("output").at("output") == "three\n");
    CHECK(editor.waitFor("output")
          == json { { "category", "stderr" }, { "output", "a.endo:3:1: check failed: overflow\n" } });
    CHECK(editor.waitFor("exited") == json { { "exitCode", 3 } });
    editor.waitFor("terminated");

    // The program is over, but the client can still ask.
    CHECK(editor.ask("stackTrace").at("message") == "the program is not stopped");
    CHECK(editor.ask("disconnect").at("success") == true);
    CHECK(editor.rest().empty());
}

TEST_CASE("DapServer.initialize", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    CHECK(editor.ask("launch", { { "program", "/a" } }).at("message") == "'initialize' has to come first");
    CHECK(editor.ask("initialize", { { "pathFormat", "uri" } }).at("success") == false);
    auto const can = editor.ask("initialize", { { "clientID", "vscode" } }).at("body");
    CHECK(can.at("supportsConfigurationDoneRequest") == true);
    CHECK(can.at("supportsTerminateRequest") == true);
    for (auto const* const name: { "supportsConditionalBreakpoints",
                                   "supportsHitConditionalBreakpoints",
                                   "supportsLogPoints",
                                   "supportsEvaluateForHovers" })
        CHECK(can.at(name) == true);
    // What is missing is not offered, so that a client does not show it.
    for (auto const* const name: { "supportsSetVariable", "supportsRestartRequest" })
        CHECK_FALSE(can.contains(name));
    // Before the program is known, no breakpoint can be set.
    CHECK(editor.ask("setBreakpoints", { { "source", { { "path", "/a" } } } }).at("message")
          == "no program was launched");
    CHECK(editor.events.empty());
}

TEST_CASE("DapServer.launch_with_mistakes", "[dap]")
{
    auto program = threeLines();
    program.mistakes = { "a.endo:1:5: there is no 'x'", "a.endo:2:1: {odd}" };
    auto editor = Editor { program };
    editor.ask("initialize");
    CHECK(editor.ask("launch", { { "program", Editor::File } }).at("message")
          == "a.endo:1:5: there is no 'x'\na.endo:2:1: {odd}");
    // The user can correct them and try again.
    program.mistakes.clear();
    CHECK(editor.ask("launch", { { "program", Editor::File } }).at("success") == true);
    CHECK(editor.ask("launch", { { "program", Editor::File } }).at("message")
          == "the program was launched already");
}

TEST_CASE("DapServer.breakpoints", "[dap]")
{
    auto program = threeLines();
    program.lines.insert(program.lines.begin() + 1, FakeLine { .output = {}, .hasCode = false });
    auto editor = Editor { program };
    editor.ask("initialize");
    editor.ask("launch", { { "program", Editor::File } });
    CHECK(editor.setBreakpoints({ 2, 9, 0 })
          == json::array(
              { { { "id", 102 }, { "verified", true }, { "line", 3 } },
                { { "id", 109 }, { "verified", false }, { "line", 9 }, { "message", "there is no code" } },
                { { "verified", false }, { "line", 0 }, { "message", "there is no such line" } } }));
    editor.waitFor("initialized");
    editor.ask("configurationDone");

    CHECK(editor.waitFor("stopped")
          == json { { "reason", "breakpoint" },
                    { "threadId", 1 },
                    { "allThreadsStopped", true },
                    { "hitBreakpointIds", { 102 } } });
    // What was printed before is there already.
    CHECK(namesOf(editor.events) == Texts { "output" });
    auto const answer = editor.ask("continue", { { "threadId", 1 } });
    CHECK(answer.at("body").at("allThreadsContinued") == true);
    editor.waitFor("terminated");
}

TEST_CASE("DapServer.breakpoints_while_the_program_runs", "[dap]")
{
    auto program = threeLines();
    program.lines[0].isEndless = true;
    auto editor = Editor { program };
    editor.start();
    editor.waitFor("output");
    CHECK(editor.setBreakpoints({ 3 }).at(0).at("verified") == true);
    CHECK(editor.setBreakpoints({}).empty());
}

TEST_CASE("DapServer.conditions_hit_counts_and_messages_of_breakpoints", "[dap]")
{
    using endo::debugger::HitComparison;
    using endo::debugger::WantedBreakpoint;

    auto program = threeLines();
    program.problem = "it is no 'bool'";
    auto editor = Editor { program };
    editor.ask("initialize");
    editor.ask("launch", { { "program", Editor::File } });
    auto const answers = editor
                             .ask("setBreakpoints", json::parse(R"({ "source": { "path": "/project/a.endo" },
                                  "breakpoints": [{ "line": 1, "hitCondition": "often" },
                                                  { "line": 2, "condition": "x > 1", "hitCondition": "% 5" },
                                                  { "line": 3, "logMessage": "{x}" }] })"))
                             .at("body")
                             .at("breakpoints");
    REQUIRE(answers.size() == 3);
    // The program does not stop at it as if it had no condition.
    CHECK(answers[0].at("verified") == false);
    CHECK_THAT(answers[0].at("message").get<std::string>(), ContainsSubstring("hit count"));
    CHECK(answers[1].at("verified") == true);
    CHECK(program.breakpoints
          == std::vector {
              WantedBreakpoint { .line = 2,
                                 .condition = "x > 1",
                                 .hits = { { .comparison = HitComparison::Multiple, .number = 5 } },
                                 .logMessage = {} },
              WantedBreakpoint { .line = 3, .condition = {}, .hits = std::nullopt, .logMessage = "{x}" } });

    // What is wrong with the condition comes with the stop, and as output.
    editor.ask("configurationDone");
    auto const stop = editor.waitFor("stopped");
    CHECK(stop.at("hitBreakpointIds") == json { 102 });
    CHECK(stop.at("text") == "it is no 'bool'");
    CHECK(std::ranges::contains(editor.events,
                                json { { "category", "console" }, { "output", "it is no 'bool'\n" } },
                                [](json const& event) { return event.value("body", json {}); }));
}

TEST_CASE("DapServer.evaluates_expressions", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.start({}, { 2 });
    editor.waitFor("stopped");
    auto const value = editor.ask("evaluate", { { "expression", "x + 1" }, { "frameId", 1 } }).at("body");
    CHECK(value.at("result") == "<x + 1>");
    CHECK(value.at("type") == "i64");
    CHECK(editor.ask("variables", { { "variablesReference", value.at("variablesReference") } }).at("success")
          == true);
    CHECK(editor.ask("evaluate", { { "expression", "x" } }).at("success") == true);
    auto const refused = editor.ask("evaluate", { { "expression", "x" }, { "frameId", 2 } });
    CHECK(refused.at("success") == false);
    CHECK(refused.at("message") == "no value in frame 1");
}

TEST_CASE("DapServer.breakpoints_on_other_things", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.start({}, { 3 });
    editor.waitFor("stopped");

    CHECK(editor.ask("setExceptionBreakpoints", { { "filters", json::array() } }).at("success") == true);
    CHECK(editor.ask("setFunctionBreakpoints", { { "breakpoints", { { { "name", "f" } } } } })
              .at("body")
              .at("breakpoints")
              .at(0)
              .at("verified")
          == false);
}

TEST_CASE("DapServer.steps", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.start({ { "stopOnEntry", true } });
    CHECK(editor.waitFor("stopped").at("reason") == "entry");
    auto const lineNow = [&] {
        return editor.ask("stackTrace", { { "threadId", 1 } }).at("body").at("stackFrames").at(0).at("line");
    };
    CHECK(lineNow() == 1);
    CHECK(editor.ask("next", { { "threadId", 1 } }).at("success") == true);
    CHECK(editor.waitFor("stopped").at("reason") == "step");
    CHECK(lineNow() == 2);
    CHECK(editor.ask("stepIn").at("success") == true);
    editor.waitFor("stopped");
    CHECK(lineNow() == 3);
    CHECK(editor.ask("stepOut").at("success") == true);
    editor.waitFor("terminated");
    CHECK(editor.ask("next").at("message") == "the program is not stopped");
}

TEST_CASE("DapServer.the_answer_comes_before_the_next_stop", "[dap]")
{
    auto program =
        FakeProgram { .lines = std::vector(200, FakeLine {}), .end = {}, .mistakes = {}, .options = {} };
    auto editor = Editor { program };
    editor.start({ { "stopOnEntry", true } });
    editor.waitFor("stopped");
    for ([[maybe_unused]] auto const step: std::views::iota(1, 200))
    {
        editor.ask("next");
        CHECK(editor.events.empty());
        editor.waitFor("stopped");
    }
}

TEST_CASE("DapServer.stack_and_variables", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.start({}, { 2 });
    editor.waitFor("stopped");

    CHECK(editor.ask("threads").at("body")
          == json { { "threads", json::array({ json { { "id", 1 }, { "name", "main" } } }) } });
    auto const stack =
        editor.ask("stackTrace", { { "threadId", 1 }, { "startFrame", 0 }, { "levels", 20 } }).at("body");
    CHECK(stack.at("totalFrames") == 2);
    auto const& frames = stack.at("stackFrames");
    REQUIRE(frames.size() == 2);
    CHECK(frames[0].at("name") == "top level");
    CHECK(frames[0].at("line") == 2);
    CHECK(frames[0].at("column") == 5);
    CHECK(frames[0].at("source") == json { { "name", "a.endo" }, { "path", Editor::File } });
    CHECK_FALSE(frames[1].contains("source"));
    // A page of it: the numbers of the frames stay the same.
    auto const page = editor.ask("stackTrace", { { "startFrame", 1 }, { "levels", 1 } }).at("body");
    CHECK(page.at("stackFrames") == json::array({ frames[1] }));

    auto const scopes = editor.ask("scopes", { { "frameId", frames[0].at("id") } }).at("body").at("scopes");
    REQUIRE(scopes.size() == 2);
    CHECK(scopes[0].at("name") == "Locals");
    CHECK(scopes[1].at("name") == "Top level");
    CHECK(editor.ask("scopes", { { "frameId", frames[1].at("id") } }).at("body").at("scopes").empty());
    CHECK(editor.ask("scopes", { { "frameId", 77 } }).at("message") == "there is no such frame");

    auto const variablesOf = [&](json const& owner, json arguments = json::object()) {
        arguments["variablesReference"] = owner.at("variablesReference");
        return editor.ask("variables", arguments);
    };
    auto const locals = variablesOf(scopes[0]).at("body").at("variables");
    REQUIRE(locals.size() == 2);
    CHECK(locals[0]
          == json { { "name", "line" }, { "value", "2" }, { "type", "i64" }, { "variablesReference", 0 } });
    CHECK(locals[1].at("value") == "[a; b]");
    auto const parts = variablesOf(locals[1], { { "start", 1 }, { "count", 5 } }).at("body").at("variables");
    REQUIRE(parts.size() == 1);
    CHECK(parts[0].at("name") == "[1]");
    CHECK(variablesOf(scopes[1]).at("body").at("variables").empty());

    editor.setBreakpoints({ 3 });
    editor.ask("continue");
    editor.waitFor("stopped");
    CHECK(variablesOf(scopes[0]).at("message") == "the program has gone on since");
}

TEST_CASE("DapServer.counting_from_zero", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.ask("initialize", { { "linesStartAt1", false }, { "columnsStartAt1", false } });
    editor.ask("launch", { { "program", Editor::File } });
    CHECK(editor.setBreakpoints({ 0 })
          == json::array({ { { "id", 101 }, { "verified", true }, { "line", 0 } } }));
    editor.ask("configurationDone");
    editor.waitFor("stopped");
    auto const frame = editor.ask("stackTrace").at("body").at("stackFrames").at(0);
    CHECK(frame.at("line") == 0);
    CHECK(frame.at("column") == 4);
}

TEST_CASE("DapServer.pause_and_terminate", "[dap]")
{
    auto program = threeLines();
    program.lines[1].isEndless = true;
    auto editor = Editor { program };
    editor.start();
    editor.waitFor("output");
    CHECK(editor.ask("stackTrace").at("message") == "the program is not stopped");
    CHECK(editor.ask("pause", { { "threadId", 1 } }).at("success") == true);
    CHECK(editor.waitFor("stopped").at("reason") == "pause");
    editor.ask("continue");
    CHECK(editor.ask("terminate").at("success") == true);
    CHECK(editor.waitFor("exited").at("exitCode") == 130);
    CHECK(program.terminations == 1);
    CHECK_FALSE(program.isGone);
}

TEST_CASE("DapServer.whoever_goes_ends_the_program", "[dap]")
{
    auto program = threeLines();
    program.lines[0].isEndless = true;
    auto editor = Editor { program };
    editor.start({}, { 2 });
    editor.waitFor("output");
    SECTION("with a word")
    {
        CHECK(editor.ask("disconnect", { { "restart", false } }).at("success") == true);
        // All that the program told came before.
        CHECK(namesOf(editor.events) == Texts { "exited", "terminated" });
        editor.events.clear();
        CHECK(editor.rest().empty());
    }
    SECTION("without a word")
    {
        CHECK(namesOf(editor.rest()) == Texts { "exited", "terminated" });
    }
    SECTION("while it is stopped")
    {
        editor.ask("pause");
        editor.waitFor("stopped");
        CHECK(namesOf(editor.rest()) == Texts { "exited", "terminated" });
    }
    CHECK(program.isGone);
}

TEST_CASE("DapServer.without_the_debugger", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.ask("initialize");
    editor.ask("launch", { { "program", Editor::File }, { "noDebug", true }, { "stopOnEntry", true } });
    CHECK(program.options->stopAtStart == endo::debugger::StopAtStart::No);
    auto const breakpoint = editor.setBreakpoints({ 2 }).at(0);
    CHECK(breakpoint.at("verified") == false);
    CHECK(breakpoint.at("message") == "the program runs without the debugger");
    CHECK(editor.ask("pause").at("success") == false);
    editor.ask("configurationDone");
    editor.waitFor("terminated");
}

TEST_CASE("DapServer.what_it_does_not_do", "[dap]")
{
    auto program = threeLines();
    auto editor = Editor { program };
    editor.ask("initialize");
    CHECK_THAT(editor.ask("attach").at("message").get<std::string>(), ContainsSubstring("use 'launch'"));
    CHECK(editor.ask("evaluate", { { "expression", "x" } }).at("message") == "no program was launched");
    CHECK(editor.ask("disassemble").at("message") == "Endo's debugger does not support 'disassemble'");
    CHECK_THAT(editor.ask("launch", { { "program", 5 } }).at("message").get<std::string>(),
               ContainsSubstring("malformed"));
    // The conversation goes on.
    editor.start();
    editor.waitFor("terminated");
}

TEST_CASE("DapServer.odd_messages", "[dap]")
{
    auto const conversation = [](std::vector<std::string> const& bodies) {
        auto text = std::string {};
        for (auto const& body: bodies)
            text += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        auto input = std::istringstream { text };
        auto output = std::ostringstream {};
        auto program = threeLines();
        auto launcher = FakeLauncher { program };
        DapServer { input, output, launcher }.run();
        auto sent = std::istringstream { output.str() };
        return endo::editor_protocol::readAllMessages(sent);
    };
    // Nobody waits for an answer to these.
    auto const answers = conversation({ "{ no json",
                                        "[1]",
                                        R"({ "type": "event", "seq": 1, "event": "x" })",
                                        R"({ "type": 5 })",
                                        R"({ "type": "request", "seq": 7, "command": "initialize" })" });
    REQUIRE(answers.size() == 1);
    CHECK(answers[0].at("request_seq") == 7);
    CHECK(answers[0].at("success") == true);
    CHECK(conversation({ R"({ "type": "request", "seq": 7 })" }).at(0).at("success") == false);
    CHECK(conversation({}).empty());
}
