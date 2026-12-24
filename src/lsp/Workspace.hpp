// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::lsp
{

/// The files with Endo source in the folders that the editor works on, whether they are open or not. It
/// remembers what it has read until it is told that something has changed.
class Workspace
{
  public:
    /// @param files The file system; must outlive this object.
    /// @param modules Finds the modules, with the texts of the open files; must outlive this object.
    /// @param analyzer Analyses the files; must outlive this object.
    Workspace(core::platform::FileSystem const& files,
              frontend::ModuleSource const& modules,
              frontend::Analyzer& analyzer):
        _files { files }, _modules { modules }, _analyzer { analyzer }
    {
    }

    /// Sets the folders, which the editor says after the connection has been made.
    void setFolders(std::vector<std::filesystem::path> const& folders);

    /// Forgets everything that it has read.
    void filesChanged();

    /// Forgets what depends on the text of an open file.
    /// @param path The file, as ModuleSource::canonical() gives it.
    void textChanged(std::filesystem::path const& path);

    /// Lists the files that belong together with one: all below the folders if it is in one of them, and
    /// otherwise those beside it.
    /// @param path The file, as ModuleSource::canonical() gives it.
    /// @return Their paths, as ModuleSource::canonical() gives them, sorted.
    [[nodiscard]] std::vector<std::filesystem::path> filesWith(std::filesystem::path const& path);

    /// @return All files below the folders.
    [[nodiscard]] std::vector<std::filesystem::path> const& files();

    /// @param path A file, as ModuleSource::canonical() gives it.
    /// @return Whether it is in one of the folders, and all files in them have been found. Without that,
    /// there
    ///         can be others that use it.
    [[nodiscard]] bool covers(std::filesystem::path const& path);

    /// @param path A file.
    /// @return Its text on the disk; empty if it cannot be read.
    [[nodiscard]] std::string const& textOf(std::filesystem::path const& path);

    /// @param path A file.
    /// @return What is known about it. It stays until something changes.
    [[nodiscard]] frontend::Analysis const& analysisOf(std::filesystem::path const& path);

  private:
    /// What is below the folders.
    struct Listing
    {
        std::vector<std::filesystem::path> files; ///< The files, sorted.
        bool isComplete = true;                   ///< Whether that is all of them.
    };

    [[nodiscard]] Listing const& listing();
    [[nodiscard]] bool isInFolder(std::filesystem::path const& path) const;

    core::platform::FileSystem const& _files;
    frontend::ModuleSource const& _modules;
    frontend::Analyzer& _analyzer;
    std::vector<std::filesystem::path> _folders; ///< As ModuleSource::canonical() gives them.
    std::optional<Listing> _listing;             ///< Nothing if nobody has asked.
    std::map<std::filesystem::path, std::string> _texts;
    std::map<std::filesystem::path, frontend::Analysis> _analyses;
};

} // namespace endo::lsp
