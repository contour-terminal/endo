// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <wasi/Advice.hpp>
#include <wasi/TestPrograms.hpp>

using namespace endo::wasi;
using namespace std::string_literals;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;

namespace
{

constexpr auto FolderCalls = std::string_view { "wasi:cli/environment#get-arguments import\n"
                                                "wasi:filesystem/preopens#get-directories import\n" };

/// What a program gets that was granted nothing.
VerbArguments nothingGranted()
{
    return VerbArguments { .input = "./tool.wasm" };
}

} // namespace

TEST_CASE("wasi.Advice.unsupportedWasi")
{
    using testing::assembled;
    CHECK(unsupportedWasi(assembled(testing::Preview1)) == "WASI 0.1 (wasip1)");
    CHECK(unsupportedWasi(assembled(R"((module (import "wasi_unstable" "f" (func))))"))
          == "a WASI older than 0.1");
    CHECK(unsupportedWasi(assembled(testing::Preview2)) == "WASI 0.2 (wasip2)");

    CHECK_FALSE(unsupportedWasi(assembled(testing::toolText())));
    CHECK_FALSE(unsupportedWasi(assembled(R"((module (import "env" "f" (func))))")));
    CHECK_FALSE(unsupportedWasi(assembled("(module)")));
    CHECK_FALSE(unsupportedWasi(assembled("(component)")));
    CHECK_FALSE(unsupportedWasi({}));
}

TEST_CASE("wasi.Advice.missingGrants")
{
    CHECK(missingGrants(nothingGranted(), FolderCalls)
          == std::vector {
              "'./tool.wasm' may not use any folder; to allow it, run: endo wasm run --dir . ./tool.wasm"s });
    CHECK(
        missingGrants(nothingGranted(),
                      "wasi:http/client#send import\nwasi:sockets/ip-name-lookup#resolve-addresses import\n")
        == std::vector { "'./tool.wasm' may not use the network; to allow it, run: endo wasm run "
                         "--allow-lookup NAME --allow-connect ADDRESS:PORT ./tool.wasm"s });
    CHECK(missingGrants(nothingGranted(), "wasi:cli/environment#get-environment import\n").empty());
    CHECK(missingGrants(nothingGranted(), "").empty());
}

TEST_CASE("wasi.Advice.missingGrants.granted")
{
    for (auto const option: { VerbOption::Directory, VerbOption::ReadOnlyDirectory })
    {
        auto arguments = nothingGranted();
        arguments.repeated.at(static_cast<std::size_t>(option)) = { "." };
        CHECK(missingGrants(arguments, FolderCalls).empty());
    }
    auto arguments = nothingGranted();
    arguments.options.at(static_cast<std::size_t>(VerbOption::InheritNetwork)) = "";
    CHECK(missingGrants(arguments, "wasi:sockets/types#x import\n").empty());
    CHECK(missingGrants(arguments, FolderCalls).size() == 1);
}
