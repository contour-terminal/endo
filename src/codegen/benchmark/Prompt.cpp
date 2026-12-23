// SPDX-License-Identifier: Apache-2.0

// Runs many prompt commands in one session, for the memory that a prompt needs. Nothing of a command is freed
// before the session ends. docs/internals/runtime.md has the results.
//
//   endo-prompt-benchmark compiled|interpreter print|define COUNT
//
// `print` computes and prints a number, as most lines that are typed do in the end. `define` defines a value
// and a function that use those of the command before. The times go to standard error; the operating system
// tells the memory, as `/usr/bin/time -l` does on macOS and `/usr/bin/time -v` on Linux. Without commands,
// COUNT being 0, it is that of a new session.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <format>
#include <print>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Compiler.hpp>
#include <platform/Streams.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <typedtree/Text.hpp>

namespace codegen = endo::codegen;
namespace runtime = endo::runtime;
namespace typedtree = endo::typedtree;

namespace
{

/// Drops what is printed; nobody presses Ctrl-C.
class SilentHost final: public runtime::Host
{
  public:
    [[nodiscard]] endo::platform::WriteResult write(runtime::Stream /*stream*/,
                                                    std::string_view /*text*/) noexcept override
    {
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] endo::platform::WriteResult flush() noexcept override
    {
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
};

/// The tree of `println (number + 1)`.
std::string printing(uint32_t number)
{
    return std::format(R"((tree 4 "" session "session:{0}"
  (types (0 i64) (1 unit) (2 (var 0)) (3 (fun 2 1)))
  (uses (builtin "println" (type 3) (arity 1) (generics ())))
  (main (notChecked) (cleanup)
    (callDirect (builtin "println") 1 @1:1-1:16 (typeArgs 0)
      (arith add 0 @1:10-1:15 (marks (0 overflow)) (int {0} 0 @1:10-1:11) (int 1 0 @1:14-1:15))))))",
                       number);
}

/// The tree of a command that defines the value `x` and the function `f`. All but the first use those of the
/// command before.
std::string defining(uint32_t number)
{
    auto const before = std::format("\"session:{}\"", number - 1);
    auto const uses = number == 0 ? std::string {}
                                  : std::format("(import {0} \"f\" (type 1) (arity 1) (generics)) "
                                                "(import {0} \"x\" (type 0) (arity 0) (generics))",
                                                before);
    auto const value = number == 0 ? std::string { "(int 1 0 @1:9-1:10)" }
                                   : std::format("(callDirect (import {0} \"f\") 0 @1:9-1:12 (typeArgs) "
                                                 "(import {0} \"x\" 0 @1:11-1:12 (typeArgs)))",
                                                 before);
    return std::format(R"((tree 4 "" session "session:{}"
  (types (0 i64) (1 (fun 0 0)) (2 unit))
  (uses {})
  (value 0 "x" outlivesCommand (type 0) (generics))
  (function 1 "f" outlivesCommand (type 1) (arity 1) (generics) (params (0 "a" 0)) (captures) (notChecked)
    (arith sub 0 @2:11-2:16 (marks (0 overflow))
      (local 0 0 @2:11-2:12) (topLevel 0 0 @2:15-2:16 (typeArgs))))
  (main (notChecked) (cleanup) (initTopLevel 0 2 @1:1-1:12 {}))))",
                       number,
                       uses,
                       value);
}

void run(runtime::EngineKind engine, std::string (*tree)(uint32_t), uint32_t count)
{
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;

    auto host = SilentHost {};
    auto options = runtime::SessionOptions {};
    options.engine = engine;
    auto session = runtime::Session::create(options, host);
    if (!session)
        throw std::runtime_error { session.error() };

    auto const start = Clock::now();
    auto slowest = Milliseconds {};
    for (auto const number: std::views::iota(uint32_t { 0 }, count))
    {
        auto const begin = Clock::now();
        auto const read = typedtree::fromText(tree(number));
        if (!read)
            throw std::runtime_error { read.error().front().message };
        auto module = codegen::compile(*read, {});
        if (!module)
            throw std::runtime_error { module.error().message };
        auto const ending = session->run(*std::move(module));
        if (!ending || !std::holds_alternative<runtime::Completed>(*ending))
            throw std::runtime_error { std::format(
                "command {}: {}", number, ending ? "did not complete" : ending.error()) };
        slowest = std::max(slowest, Milliseconds { Clock::now() - begin });
    }
    auto const all = Milliseconds { Clock::now() - start };
    std::println(
        stderr, "{} commands: {:.0f} ms, the slowest {:.3f} ms", count, all.count(), slowest.count());
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::vector<std::string> { argv, argv + argc };
    try
    {
        if (arguments.size() != 4 || (arguments[1] != "compiled" && arguments[1] != "interpreter")
            || (arguments[2] != "print" && arguments[2] != "define"))
            throw std::runtime_error { "usage: compiled|interpreter print|define COUNT" };
        run(arguments[1] == "compiled" ? runtime::EngineKind::Compiled : runtime::EngineKind::Interpreter,
            arguments[2] == "print" ? printing : defining,
            static_cast<uint32_t>(std::stoul(arguments[3])));
    }
    catch (std::exception const& error)
    {
        std::println(stderr, "{}", error.what());
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
