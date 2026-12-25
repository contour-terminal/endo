// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TestPrograms.hpp
/// WebAssembly programs for the tests, made from their text by Isoline.

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace endo::wasi::testing
{

/// @param text A module or component.
/// @return It as a file has it.
inline std::vector<std::byte> assembled(std::string_view text)
{
    auto bytes =
        isoline::text::compileText(text, isoline::text::TextLimits {}, isoline::component::text::Forms);
    INFO((bytes ? std::string {} : isoline::text::specMessage(bytes.error())));
    REQUIRE(bytes);
    return *std::move(bytes);
}

/// Writes a program that may be executed.
/// @param file Where.
/// @param text A module or component.
inline void writeProgram(std::filesystem::path const& file, std::string_view text)
{
    auto const bytes = assembled(text);
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.writeFile(file, { reinterpret_cast<char const*>(bytes.data()), bytes.size() }));
    REQUIRE(files.setPermissions(file, std::filesystem::perms { 0755 }));
}

/// @return The text of `testdata/tool.wat`, which says itself what it can do.
inline std::string toolText()
{
    auto text = core::platform::NativeFileSystem::instance().readFile(
        std::filesystem::path { ENDO_WASI_PROGRAMS } / "tool.wat");
    REQUIRE(text);
    return *std::move(text);
}

/// A program for WASI 0.1.
inline constexpr auto Preview1 = std::string_view { R"((module
  (import "wasi_snapshot_preview1" "proc_exit" (func $exit (param i32)))
  (memory (export "memory") 1)
  (func (export "_start") (call $exit (i32.const 0)))))" };

/// A program for WASI 0.2, by the interface that it exports.
inline constexpr auto Preview2 = std::string_view { R"((component
  (core module $m (func (export "run") (result i32) (i32.const 0)))
  (core instance $i (instantiate $m))
  (func $run (result (result)) (canon lift (core func $i "run")))
  (instance $run-instance (export "run" (func $run)))
  (export "wasi:cli/run@0.2.6" (instance $run-instance))))" };

} // namespace endo::wasi::testing
