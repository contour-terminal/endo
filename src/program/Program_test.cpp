// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Modules.hpp>
#include <program/Program.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>

using namespace endo;

namespace
{

/// Collects what programs print.
class TestHost final: public runtime::Host
{
  public:
    void write(runtime::Stream stream, std::string_view text) noexcept override
    {
        (stream == runtime::Stream::Output ? output : errors) += text;
    }

    void flush() noexcept override {}

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

    std::string output;
    std::string errors;
};

/// The modules that the sources below import.
[[nodiscard]] core::platform::testing::InMemoryFileSystem moduleFiles()
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    files.addDirectory("/w");
    files.addFile("/w/Good.endo", "let twice (x: i64): i64 = x\n");
    files.addFile("/w/Bad.endo", "let one: str = 1\n");
    return files;
}

[[nodiscard]] std::expected<program::Program, program::Rejection> compiled(std::string source)
{
    auto const files = moduleFiles();
    auto modules = frontend::FileModuleSource { files, {} };
    return program::compile("/w/t.endo", std::move(source), modules);
}

/// @return What a source prints and how it ends, or why it is rejected.
[[nodiscard]] std::string outcomeOf(std::string source)
{
    auto result = compiled(std::move(source));
    if (!result)
    {
        auto text = std::format("rejected {}\n", static_cast<int>(result.error().kind));
        for (auto const& diagnostic: result.error().diagnostics)
            text += program::toLine(diagnostic) + "\n";
        return text;
    }
    auto host = TestHost {};
    auto session = runtime::Session::create({}, host);
    REQUIRE(session.has_value());
    auto const ending = program::run(*session, *std::move(result));
    if (!ending)
        return "defect: " + ending.error();
    auto const [code, message] = program::exitOf(*ending, "t.endo");
    return std::format("{}exit {}{}{}", host.output, code, message.empty() ? "" : " ", message);
}

[[nodiscard]] program::RejectionKind kindOf(std::string source)
{
    auto const result = compiled(std::move(source));
    REQUIRE_FALSE(result.has_value());
    CHECK(std::ranges::any_of(result.error().diagnostics, [](frontend::Diagnostic const& each) {
        return each.severity == frontend::Severity::Error;
    }));
    return result.error().kind;
}

} // namespace

TEST_CASE("Program.a_source_runs")
{
    CHECK(outcomeOf("let twice (x: i32) = i64 x * 2\nprintln (twice 21)\nprintln \"end\"")
          == "42\nend\nexit 0");
}

TEST_CASE("Program.the_functions_for_commands_can_be_called")
{
    CHECK(outcomeOf("println (Command.quote \"a*b\")\nprint (Command.endLine \"c\")") == "a\\*b\nc\nexit 0");
}

TEST_CASE("Program.a_failed_check_names_its_place")
{
    CHECK(outcomeOf("#!/usr/bin/env endo\nlet f (x: i64) = 10 / x\nprintln (f 0)")
              .starts_with("exit 1 /w/t.endo:2:"));
}

TEST_CASE("Program.mistakes_have_their_places")
{
    // Of the parser, the resolver, the inference, the patterns and the rules.
    CHECK(outcomeOf("let x =\n").starts_with("rejected 0\n/w/t.endo:"));
    CHECK(outcomeOf("println nothing").starts_with("rejected 0\n/w/t.endo:1:9: "));
    CHECK(outcomeOf("let x: str = 1").starts_with("rejected 0\n/w/t.endo:1:14: expected str, got i64"));
    CHECK(outcomeOf("let f (b: bool) =\n    match b with\n    | true -> 1")
              .starts_with("rejected 0\n/w/t.endo:2:"));
    CHECK(outcomeOf("42").starts_with("rejected 0\n/w/t.endo:1:1: this value is not used"));
}

TEST_CASE("Program.mistakes_in_modules_name_their_file")
{
    CHECK(outcomeOf("import Bad\nprintln Bad.one").starts_with("rejected 0\n/w/Bad.endo:1:16: expected str"));
    CHECK(kindOf("import Missing\nprintln Missing.one") == program::RejectionKind::Mistake);
}

TEST_CASE("Program.what_is_not_supported_is_no_mistake")
{
    // Once the front end lowers these, others take their place.
    CHECK(outcomeOf("let f () =\n    (& ls)\nignore (f ())").starts_with("rejected 1\n/w/t.endo:2:"));
    // Those that only the code generator refuses.
    CHECK(kindOf("let f (x: i64)\n    requires x > 0\n    = x\nprintln (f 1)")
          == program::RejectionKind::NotSupported);
    CHECK(kindOf("import Good\nprintln (Good.twice 1)") == program::RejectionKind::NotSupported);
}
