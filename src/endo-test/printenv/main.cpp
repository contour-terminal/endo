// SPDX-License-Identifier: Apache-2.0

// endo-test-printenv: a minimal real program the E2E tests spawn to observe the environment a child
// process actually received. For every argument NAME it prints one line: the variable's value, or
// `<unset>` when the variable is not set. It always exits 0.
//
// It deliberately depends on nothing from endo, so what it reports is the OS environment of the
// child and nothing the shell could have interpreted on the way.

#include <cstdlib>
#include <print>
#include <ranges>
#include <span>

#if defined(_WIN32)
    #include <fcntl.h>
    #include <io.h>
#endif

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
        if (auto const* value = std::getenv(name))
            std::println("{}", value);
        else
            std::println("<unset>");
    }
    return EXIT_SUCCESS;
}
