// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <platform/WasmProgram.hpp>

using namespace endo::platform;
using namespace std::string_literals;

namespace
{

/// The beginning of a module and of a component.
constexpr auto Module = std::string_view { "\0asm\1\0\0\0", 8 };
constexpr auto Component = std::string_view { "\0asm\x0d\0\1\0", 8 };

} // namespace

TEST_CASE("platform.WasmProgram.isWebAssembly")
{
    struct Row
    {
        std::string_view name;
        std::string_view content;
        bool isIt;
    };

    auto files = core::platform::testing::InMemoryFileSystem {};
    for (auto const& [name, content, isIt]: {
             Row { .name = "/tool.wasm", .content = Module, .isIt = true },
             Row { .name = "/component", .content = Component, .isIt = true },
             Row { .name = "/tool.exe", .content = Module, .isIt = true },
             Row { .name = "/only-magic", .content = Module.substr(0, 4), .isIt = true },
             Row { .name = "/short", .content = Module.substr(0, 3), .isIt = false },
             Row { .name = "/empty.wasm", .content = "", .isIt = false },
             Row { .name = "/text.wasm", .content = "(module)", .isIt = false },
             Row { .name = "/script", .content = "#!/bin/sh\n", .isIt = false },
         })
    {
        CAPTURE(name);
        REQUIRE(files.writeFile(name, content));
        CHECK(isWebAssembly(files, name) == isIt);
    }
    CHECK_FALSE(isWebAssembly(files, "/missing.wasm"));
}

TEST_CASE("platform.WasmProgram.withWasmRunner")
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    REQUIRE(files.writeFile("/bin/tool.wasm", Module));
    REQUIRE(files.writeFile("/bin/tool",
                            "\x7f"
                            "ELF"));

    auto config = SpawnConfig {};
    config.program = "/bin/tool";
    config.arguments = { "--dir", "x" };
    config.environmentOverlay = { { "TOKEN", "secret" }, { "B", "" } };
    auto const native = withWasmRunner(config, files, "/bin/endo");
    CHECK(native.program == "/bin/tool");
    CHECK(native.arguments == config.arguments);

    config.program = "/bin/tool.wasm";
    config.processGroup = 0;
    auto const hosted = withWasmRunner(config, files, "/bin/endo");
    CHECK(hosted.program == "/bin/endo");
    // The option of the program stays one of the program, and nobody can read the value.
    CHECK(
        hosted.arguments
        == std::vector {
            "wasm"s, "run"s, "--env"s, "TOKEN"s, "--env"s, "B"s, "--"s, "/bin/tool.wasm"s, "--dir"s, "x"s });
    CHECK(hosted.environmentOverlay == config.environmentOverlay);
    CHECK(hosted.processGroup == config.processGroup);
}
