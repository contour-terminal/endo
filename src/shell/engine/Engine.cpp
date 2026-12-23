// SPDX-License-Identifier: Apache-2.0
#include <shell/CompileCommand.hpp>
#include <shell/engine/Engine.hpp>

#include <core/Overloaded.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <print>
#include <string>
#include <string_view>
#include <variant>

#include <codegen/Compiler.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>

namespace endo::engine
{

namespace
{

    /// The exit code of a program that Ctrl-C ended.
    constexpr auto CancelledExitCode = 130;

    /// Lets a program use the standard streams of this process.
    class ProcessHost final: public runtime::Host
    {
      public:
        void write(runtime::Stream stream, std::string_view text) noexcept override
        {
            auto* const file = stream == runtime::Stream::Output ? stdout : stderr;
            std::fwrite(text.data(), 1, text.size(), file);
        }

        /// Never reports a press: nothing catches Ctrl-C yet, so it ends the process at once.
        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
    };

    /// Says why a program failed, unless it did that itself.
    /// @param file The file of the tree.
    /// @param ending How the program ended.
    /// @return The exit code.
    int report(std::string_view file, runtime::Ending const& ending)
    {
        return std::visit(core::Overloaded {
                              [](runtime::Completed const&) { return EXIT_SUCCESS; },
                              [](runtime::Failure const& failure) {
                                  std::println(stderr,
                                               "{}:{}:{}: check failed: {}",
                                               failure.file,
                                               failure.range.line,
                                               failure.range.column,
                                               toString(failure.kind));
                                  return EXIT_FAILURE;
                              },
                              [&](runtime::RuntimeFailure const& failure) {
                                  std::println(stderr, "{}: check failed: {}", file, failure.message);
                                  return EXIT_FAILURE;
                              },
                              [](runtime::Exited const& exited) { return exited.code; },
                              [](runtime::Cancelled const&) { return CancelledExitCode; },
                              [&](runtime::Abandoned const& abandoned) {
                                  std::println(stderr, "{}: {}", file, abandoned.reason);
                                  return EXIT_FAILURE;
                              },
                          },
                          ending);
    }

} // namespace

int runTreeFile(std::string_view path)
{
    auto const fail = [](std::string_view message) {
        std::println(stderr, "endo: {}", message);
        return EXIT_FAILURE;
    };

    auto const text = compile::readScriptSource(path);
    if (!text)
        return fail(text.error());

    auto const tree = typedtree::fromText(*text);
    if (!tree)
    {
        for (auto const& error: tree.error())
            std::println(stderr, "{}:{}:{}: {}", path, error.line, error.column, error.message);
        return EXIT_FAILURE;
    }

    auto module = codegen::compile(*tree, {});
    if (!module)
        return fail(module.error().message);

    auto host = ProcessHost {};
    auto session = runtime::Session::create({}, host);
    if (!session)
        return fail(session.error());

    auto const ending = session->run(*std::move(module));
    return ending ? report(path, *ending) : fail(ending.error());
}

} // namespace endo::engine
