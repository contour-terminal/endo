// SPDX-License-Identifier: Apache-2.0
//
// endo-write-limits: the build tool that checks the library written in Endo, and writes what its functions
// need of their type variables as a C++ source.
//
//     endo-write-limits <output.cpp>
//
// The output defines endo::frontend::embeddedLimits() (EmbeddedLimits.hpp). A mistake in the library, or a
// function whose limits are not known or whose `uses` is wrong, fails the build.

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <span>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/EmbeddedLimits.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Library.hpp>

// The tool cannot have what it is about to write.
endo::frontend::EmbeddedLimits endo::frontend::embeddedLimits() noexcept
{
    return {};
}

namespace
{

/// Prints errors in the library.
/// @return The exit code.
int refuse(std::vector<endo::frontend::Diagnostic> const& errors)
{
    for (auto const& error: errors)
        std::cerr << std::format(
            "{}:{}:{}: error: {}\n", error.file, error.range.line, error.range.column, error.message);
    return EXIT_FAILURE;
}

} // namespace

int main(int argc, char const* argv[])
{
    using namespace endo::frontend;
    try
    {
        auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
        if (arguments.size() != 2)
        {
            std::cerr << "usage: endo-write-limits <output.cpp>\n";
            return EXIT_FAILURE;
        }
        auto const files = embeddedLibraryFiles();
        auto const library = checkLibrary(files, ShellProperties);
        if (!library)
            return refuse(library.error());
        if (auto const wrong = checkLibraryEffects(*library); !wrong.empty())
            return refuse(wrong);
        // As endo does at its start, where it would be too late to find that a function is missing.
        if (auto const loaded =
                Catalogue::load(files, library->limits, ShellProperties, MissingLimits::Refused);
            !loaded)
            return refuse(loaded.error());

        auto const path = std::filesystem::path { arguments[1] };
        auto file = std::ofstream { path, std::ios::binary };
        file << sourceOf(library->limits);
        file.close();
        if (!file)
        {
            std::cerr << path.string() << ": error: cannot write the file\n";
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (std::exception const& error)
    {
        std::cerr << "endo-write-limits: error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
