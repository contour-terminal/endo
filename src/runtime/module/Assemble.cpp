// SPDX-License-Identifier: Apache-2.0
//
// endo-assemble-wat: the build tool that turns the text of a module into its bytes, as they are or in a C++
// source.
//
//     endo-assemble-wat <input.wat> <output.wasm>
//     endo-assemble-wat <input.wat> <output.cpp>
//
// A C++ source defines a function that is named after the input, such as endo::runtime::runtimeModule() for
// runtime.wat (RuntimeModule.hpp). With --unshared, its memory is not shared. A line `;; include: FILE`
// stands for the text of a file beside the input. The tool runs on the machine that builds endo; see
// CMakeLists.txt for cross-compiling.

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace
{

/// How many bytes stand on one line of the output, which keeps lines short enough for every compiler.
constexpr auto BytesPerLine = std::size_t { 8 };

/// Reads the whole file @p path.
/// @param path The file.
/// @return Its content, never empty; or a message saying why not.
std::expected<std::string, std::string> readFile(std::filesystem::path const& path)
{
    // Windows does not open a directory, but says that its size is 0. Elsewhere it is the other way around: a
    // directory can be opened, but has no size.
    auto file = std::ifstream { path, std::ios::binary };
    if (!file)
        return std::unexpected { std::format("{}: error: cannot read the file", path.string()) };
    auto failure = std::error_code {};
    auto const size = std::filesystem::file_size(path, failure);
    if (failure)
        return std::unexpected { std::format(
            "{}: error: cannot read the file: {}", path.string(), failure.message()) };
    if (size == 0)
        return std::unexpected { std::format("{}: error: the file is empty", path.string()) };

    auto content = std::string(static_cast<std::size_t>(size), '\0');
    // Sets the stream's state to failed unless it reads all of them.
    if (!file.read(content.data(), static_cast<std::streamsize>(content.size())))
        return std::unexpected { std::format("{}: error: cannot read the file", path.string()) };
    return content;
}

/// A text that was put together from files.
struct Source
{
    /// Where a line comes from.
    struct Origin
    {
        std::filesystem::path path; ///< The file.
        std::size_t line = 0;       ///< The line in it, from 1.
    };

    std::string text;            ///< The whole text.
    std::vector<Origin> origins; ///< One for each line.
};

/// Reads a module, and puts in the files that it includes.
/// @param path The file. What is included cannot include anything itself.
/// @return The text; or a message saying which file cannot be read.
std::expected<Source, std::string> readSource(std::filesystem::path const& path)
{
    constexpr auto Include = std::string_view { "  ;; include: " };
    auto source = Source {};
    auto const add = [&](std::filesystem::path const& file, std::size_t line, std::string_view text) {
        source.text += text;
        source.text += '\n';
        source.origins.push_back({ .path = file, .line = line });
    };
    auto const linesOf = [](std::string_view text) {
        return text | std::views::split('\n')
               | std::views::transform([](auto const& line) { return std::string_view { line }; })
               | std::ranges::to<std::vector>();
    };
    auto const main = readFile(path);
    if (!main)
        return std::unexpected { main.error() };
    auto number = std::size_t { 0 };
    for (auto const line: linesOf(*main))
    {
        ++number;
        add(path, number, line);
        if (!line.starts_with(Include))
            continue;
        auto const name = line.substr(Include.size());
        auto const included = path.parent_path() / name.substr(0, name.find('\r'));
        auto const content = readFile(included);
        if (!content)
            return std::unexpected { content.error() };
        auto inside = std::size_t { 0 };
        for (auto const part: linesOf(*content))
            add(included, ++inside, part);
    }
    return source;
}

/// Makes the memory of a module one that only one thread can use, for surroundings that do not have others.
/// @param text The module's text.
void unshare(std::string& text)
{
    constexpr auto Shared = std::string_view { " shared))" };
    for (auto at = text.find(Shared); at != std::string::npos; at = text.find(Shared, at))
        text.replace(at, Shared.size(), "))");
}

/// Assembles a module.
/// @param source The module's text.
/// @return The module's bytes; or a message with line and column, in the form compilers use.
std::expected<std::vector<std::byte>, std::string> assemble(Source const& source)
{
    return isoline::text::compileText(source.text, isoline::text::TextLimits {})
        .transform_error([&](isoline::text::TextError const& error) {
            auto const line = std::clamp<std::size_t>(error.position.line, 1, source.origins.size());
            auto const& origin = source.origins.at(line - 1);
            return std::format("{}:{}:{}: error: {}",
                               origin.path.string(),
                               origin.line,
                               error.position.column,
                               isoline::text::specMessage(error));
        });
}

/// The C++ source that holds @p bytes.
/// @param bytes The module.
/// @param name The name of the module, from which the name of the function is made.
/// @return The source.
std::string sourceWith(std::span<std::byte const> bytes, std::string_view name)
{
    auto source = std::format("// Generated by endo-assemble-wat. Do not edit.\n"
                              "#include <runtime/RuntimeModule.hpp>\n"
                              "\n"
                              "#include <array>\n"
                              "#include <cstddef>\n"
                              "#include <span>\n"
                              "\n"
                              "namespace\n"
                              "{{\n"
                              "constexpr auto Bytes = std::array<std::byte, {}> {{\n",
                              bytes.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, bytes.size()))
        source += std::format("{}std::byte {{ 0x{:02x} }},{}",
                              index % BytesPerLine == 0 ? "    " : " ",
                              std::to_integer<unsigned>(bytes[index]),
                              (index + 1) % BytesPerLine == 0 || index + 1 == bytes.size() ? "\n" : "");
    source += "};\n"
              "} // namespace\n"
              "\n"
              "std::span<std::byte const> endo::runtime::"
              + std::string { name }
              + "Module() noexcept\n"
                "{\n"
                "    return Bytes;\n"
                "}\n";
    return source;
}

/// @param bytes The module.
/// @return The same bytes as text, to write them.
std::string textOf(std::span<std::byte const> bytes)
{
    return bytes | std::views::transform([](std::byte byte) { return std::to_integer<char>(byte); })
           | std::ranges::to<std::string>();
}

/// Writes @p content to the file @p path.
/// @param path The file.
/// @param content What it is to hold.
/// @return Nothing; or a message saying why not.
std::expected<void, std::string> writeFile(std::filesystem::path const& path, std::string_view content)
{
    auto file = std::ofstream { path, std::ios::binary };
    file << content;
    file.close();
    if (!file)
        return std::unexpected { std::format("{}: error: cannot write the file", path.string()) };
    return {};
}

/// Does what the command line asks for.
/// @param arguments The command line without the program's name.
/// @return Nothing; or a message saying what went wrong.
std::expected<void, std::string> run(std::span<char const* const> arguments)
{
    auto const isUnshared = arguments.size() == 3 && std::string_view { arguments[2] } == "--unshared";
    if (arguments.size() != 2 && !isUnshared)
        return std::unexpected { std::string {
            "usage: endo-assemble-wat <input.wat> <output.wasm|output.cpp> [--unshared]" } };
    auto const input = std::filesystem::path { arguments[0] };
    auto const output = std::filesystem::path { arguments[1] };
    return readSource(input)
        .and_then([&](Source source) {
            if (isUnshared)
                unshare(source.text);
            return assemble(source);
        })
        .and_then([&](std::vector<std::byte> const& bytes) {
            return writeFile(output,
                             output.extension() == ".wasm" ? textOf(bytes)
                                                           : sourceWith(bytes, input.stem().string()));
        });
}

} // namespace

int main(int argc, char const* argv[])
{
    try
    {
        auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
        if (auto const done = run(arguments.subspan(arguments.empty() ? 0 : 1)); !done)
        {
            std::cerr << done.error() << '\n';
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (std::exception const& error)
    {
        std::cerr << "endo-assemble-wat: error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
