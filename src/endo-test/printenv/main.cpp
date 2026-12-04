// SPDX-License-Identifier: Apache-2.0

// endo-test-printenv: a minimal real program the E2E tests spawn to observe the environment a child
// process actually received. For every argument NAME it prints one line: the variable's value, or
// `<unset>` when the variable is not set. It always exits 0.
//
// It deliberately depends on nothing from endo, so what it reports is the OS environment of the
// child and nothing the shell could have interpreted on the way.

#include <cstdlib>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>

#if defined(_WIN32)
    #include <Windows.h>
    #include <fcntl.h>
    #include <io.h>
#endif

namespace
{

/// Reads @p name from this process's environment as UTF-8.
std::optional<std::string> readVariable(char const* name)
{
#if defined(_WIN32)
    // The narrow getenv() converts through the ANSI code page and would mangle non-ASCII values;
    // read the UTF-16 environment and convert it to UTF-8 instead. Names are ASCII.
    auto const wideName = std::wstring(name, name + std::char_traits<char>::length(name));
    auto const size = GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
    if (size == 0)
        return std::nullopt;
    auto wide = std::wstring(size, L'\0');
    auto const length = GetEnvironmentVariableW(wideName.c_str(), wide.data(), size);
    wide.resize(length);
    if (wide.empty())
        return std::string {};
    auto const wideLength = static_cast<int>(wide.size());
    auto const utf8Size =
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLength, nullptr, 0, nullptr, nullptr);
    auto utf8 = std::string(static_cast<std::size_t>(utf8Size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), wideLength, utf8.data(), utf8Size, nullptr, nullptr);
    return utf8;
#else
    if (auto const* value = std::getenv(name))
        return std::string(value);
    return std::nullopt;
#endif
}

} // namespace

int main(int argc, char const* argv[])
{
#if defined(_WIN32)
    // Lines end in "\n" on every platform: a text-mode stdout would turn them into "\r\n", and the
    // value a test captures would carry the "\r".
    (void) _setmode(_fileno(stdout), _O_BINARY);
#endif
    auto const args = std::span(argv, static_cast<std::size_t>(argc));
    for (auto const* name: args | std::views::drop(1))
    {
        if (auto const value = readVariable(name))
            std::println("{}", *value);
        else
            std::println("<unset>");
    }
    return EXIT_SUCCESS;
}
