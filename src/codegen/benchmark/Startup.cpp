// SPDX-License-Identifier: Apache-2.0

// Measures the steps from nothing to a program that has run. Each happens once per process, as in endo, so
// that caches and memory are cold: start it many times and compare. docs/internals/runtime.md has the
// results.
//
//   endo-startup-benchmark compiled|interpreter FILE.tree   times every step of running a tree
//   endo-startup-benchmark save FILE                        writes the machine code of the runtime module
//   endo-startup-benchmark load FILE                        times loading that instead of compiling it
//
// The times go to standard error, one line each.

#include <core/Random.hpp>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/Compiler.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <runtime/SharedRuntime.hpp>
#include <typedtree/Text.hpp>

namespace api = isoline::api;
namespace cache = isoline::cache;
namespace codegen = endo::codegen;
namespace runtime = endo::runtime;
namespace typedtree = endo::typedtree;

namespace
{

/// Prints to standard output; nobody presses Ctrl-C.
class OutputHost final: public runtime::Host
{
  public:
    endo::platform::WriteResult write(runtime::Stream /*stream*/, std::string_view text) noexcept override
    {
        std::fwrite(text.data(), 1, text.size(), stdout);
        return endo::platform::WriteResult::Complete;
    }

    endo::platform::WriteResult flush() noexcept override
    {
        std::fflush(stdout);
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
};

/// Calls @p step and prints how long it took.
/// @return What it returned.
decltype(auto) timed(std::string_view name, auto&& step)
{
    struct Stopwatch
    {
        std::string_view name;
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        explicit Stopwatch(std::string_view what): name { what } {}

        Stopwatch(Stopwatch const&) = delete;
        Stopwatch(Stopwatch&&) = delete;
        Stopwatch& operator=(Stopwatch const&) = delete;
        Stopwatch& operator=(Stopwatch&&) = delete;

        ~Stopwatch()
        {
            auto const elapsed = std::chrono::steady_clock::now() - start;
            std::println(
                stderr, "{}: {:.3f} ms", name, std::chrono::duration<double, std::milli>(elapsed).count());
        }
    };

    auto const stopwatch = Stopwatch { name };
    return std::forward<decltype(step)>(step)();
}

/// @return The value of @p result.
/// @throws std::runtime_error if there is none.
auto need(auto result, std::string_view what)
{
    if (!result)
        throw std::runtime_error { std::string { what } + " failed" };
    return *std::move(result);
}

std::string readFile(std::string const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        throw std::runtime_error { "cannot read " + path };
    return { std::istreambuf_iterator<char> { file }, {} };
}

void runTree(runtime::EngineKind kind, std::string const& path)
{
    auto const text = readFile(path);
    auto const engine = kind == runtime::EngineKind::Compiled ? api::ExecutionEngine::Compiled
                                                              : api::ExecutionEngine::Interpreter;
    timed("load the runtime module", [&] { static_cast<void>(runtime::sharedRuntime(engine)); });

    auto host = OutputHost {};
    auto options = runtime::SessionOptions {};
    options.engine = kind;
    auto session = timed("make a session",
                         [&] { return need(runtime::Session::create(options, host), "making a session"); });
    auto const tree =
        timed("read the tree", [&] { return need(typedtree::fromText(text), "reading the tree"); });
    auto module = timed("generate code", [&] { return need(codegen::compile(tree, {}), "generating code"); });
    timed("load and run the program",
          [&] { static_cast<void>(need(session.run(std::move(module)), "running")); });
}

void save(std::string const& path)
{
    auto const engine = api::Engine { runtime::configFor(api::ExecutionEngine::Compiled) };
    auto const module = runtime::runtimeModule();
    // Whoever loads this trusts the file, so the key is not kept.
    auto const object =
        cache::sealObject(cache::MacKey::generate(core::systemRandom()),
                          cache::ObjectContents {
                              .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(module) },
                              .identity = engine.identity(),
                              .moduleBytes = module,
                              .payload = need(engine.precompile(module), "compiling the runtime module"),
                          });
    auto file = std::ofstream { path, std::ios::binary };
    for (auto const byte: object.bytes())
        file.put(std::to_integer<char>(byte));
    std::println(stderr, "module: {} bytes, object: {} bytes", module.size(), object.bytes().size());
}

void load(std::string const& path)
{
    auto const engine = timed(
        "make an engine", [] { return api::Engine { runtime::configFor(api::ExecutionEngine::Compiled) }; });
    auto const text = timed("read the object", [&] { return readFile(path); });
    timed("load the object", [&] {
        auto const bytes = std::as_bytes(std::span { text });
        auto const object =
            need(cache::acceptFromTrustedChannel({ bytes.begin(), bytes.end() }, {}), "accepting the object");
        auto const module = engine.loadPrecompiled(object, {});
        if (!module)
            throw std::runtime_error { api::describe(module.error()) };
    });
}

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::vector<std::string> { argv, argv + argc };
    try
    {
        if (arguments.size() != 3)
            throw std::runtime_error { "usage: compiled|interpreter FILE.tree, save|load FILE" };
        auto const& mode = arguments[1];
        if (mode == "compiled")
            runTree(runtime::EngineKind::Compiled, arguments[2]);
        else if (mode == "interpreter")
            runTree(runtime::EngineKind::Interpreter, arguments[2]);
        else if (mode == "save")
            save(arguments[2]);
        else if (mode == "load")
            load(arguments[2]);
        else
            throw std::runtime_error { "unknown mode " + mode };
    }
    catch (std::exception const& error)
    {
        std::println(stderr, "{}", error.what());
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
