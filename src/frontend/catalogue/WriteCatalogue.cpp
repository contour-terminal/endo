// SPDX-License-Identifier: Apache-2.0
//
// endo-write-catalogue: the build tool that checks the library written in Endo, and writes the catalogue of
// the whole library as a C++ source.
//
//     endo-write-catalogue <output.cpp>
//
// The output defines endo::frontend::embeddedCatalogue() (EmbeddedCatalogue.hpp). A mistake in the library,
// or a function whose limits are not known or whose `uses` is wrong, fails the build.

#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/EmbeddedCatalogue.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Library.hpp>

// The tool cannot have what it is about to write.
endo::frontend::EmbeddedCatalogue endo::frontend::embeddedCatalogue() noexcept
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
            std::cerr << "usage: endo-write-catalogue <output.cpp>\n";
            return EXIT_FAILURE;
        }
        auto const files = embeddedLibraryFiles();
        auto const library = checkLibrary(files, ShellProperties);
        if (!library)
            return refuse(library.error());
        if (auto const wrong = checkLibraryEffects(*library); !wrong.empty())
            return refuse(wrong);
        // At the start of endo, it would be too late to find that the limits of a function are missing.
        auto const catalogue =
            Catalogue::load(files, library->limits, ShellProperties, MissingLimits::Refused);
        if (!catalogue)
            return refuse(catalogue.error());
        auto const source = sourceOf(*catalogue, files);
        if (!source)
            throw std::runtime_error { source.error() };

        auto const path = std::filesystem::path { arguments[1] };
        auto file = std::ofstream { path, std::ios::binary };
        file << *source;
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
        std::cerr << "endo-write-catalogue: error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
