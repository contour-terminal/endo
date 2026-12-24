// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include <frontend/check/FileKind.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

namespace
{
    /// The files with any path that run in the session of the user.
    constexpr auto InitFile = std::string_view { "init.endo" };
    constexpr auto SessionFiles = std::to_array<std::string_view>({ InitFile, ".local-env.endo" });

    /// The folder of the files that complete the arguments of commands.
    constexpr auto CompletersFolder = std::string_view { "completers" };
} // namespace

std::string fileOfModule(std::string_view module)
{
    auto file = std::string { module };
    std::ranges::replace(file, '.', '/');
    return file.append(EndoExtension);
}

typedtree::FileKind fileKindOf(std::filesystem::path const& path)
{
    auto const file = path.lexically_normal();
    auto const name = core::pathToUtf8(file.filename());
    if (name.ends_with(EndoExtension))
    {
        auto const stem = std::string_view { name }.substr(0, name.size() - EndoExtension.size());
        if (syntax::isCapitalized(stem) && syntax::isNameText(stem))
            return typedtree::FileKind::Module;
    }
    if (std::ranges::contains(SessionFiles, std::string_view { name })
        || core::pathToUtf8(file.parent_path().filename()) == CompletersFolder)
        return typedtree::FileKind::Session;
    return typedtree::FileKind::Script;
}

PropertyAccess propertyAccessOf(std::filesystem::path const& path)
{
    if (fileKindOf(path) != typedtree::FileKind::Session)
        return PropertyAccess::None;
    auto const name = core::pathToUtf8(path.lexically_normal().filename());
    return std::ranges::contains(SessionFiles, std::string_view { name }) ? PropertyAccess::Full
                                                                          : PropertyAccess::ReadOnly;
}

FileAccess fileAccessOf(std::filesystem::path const& path)
{
    auto const isInit = core::pathToUtf8(path.lexically_normal().filename()) == InitFile;
    return { .properties = propertyAccessOf(path),
             .sources = isInit ? SourceAccess::Allowed : SourceAccess::Refused };
}

} // namespace endo::frontend
