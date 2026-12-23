// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <initializer_list>
#include <map>

#include <frontend/check/AliasingFileSystem_testing.hpp>

namespace endo::frontend::testing
{

/// A file system in memory with links to files. Unlike in InMemoryFileSystem, the canonical path of a link is
/// that of the file.
class LinkedFileSystem final: public AliasingFileSystem
{
  public:
    /// A link.
    struct Link
    {
        Path path;   ///< The link.
        Path target; ///< The file that it stands for.
    };

    /// @param files The files.
    /// @param links The links to them.
    LinkedFileSystem(std::initializer_list<core::platform::testing::FileEntry> files,
                     std::initializer_list<Link> links):
        AliasingFileSystem { files }
    {
        for (auto const& link: links)
        {
            this->files().addSymlink(link.path, link.target);
            _links.emplace(this->files().weaklyCanonical(link.path),
                           this->files().weaklyCanonical(link.target));
        }
    }

  private:
    [[nodiscard]] Path stored(Path const& path) const override
    {
        auto const whole = files().weaklyCanonical(path);
        auto const link = _links.find(whole);
        return link != _links.end() ? link->second : whole;
    }

    std::map<Path, Path> _links;
};

} // namespace endo::frontend::testing
