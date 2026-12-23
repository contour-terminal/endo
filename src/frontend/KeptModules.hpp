// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Modules.hpp>

namespace endo::frontend
{

/// Finds modules in another source and keeps them, so that no file is read again until it is said to have
/// changed. It also keeps that a module was not found.
class KeptModules final: public ModuleSource
{
  public:
    /// @param source The other source; must outlive this object.
    explicit KeptModules(ModuleSource& source): _source { source } {}

    [[nodiscard]] std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override;
    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override;
    [[nodiscard]] std::vector<std::string> namesIn(std::string_view folder,
                                                   std::filesystem::path const& importer) override;

    /// Lets the other source forget, but keeps the modules: only filesChanged() and textChanged() end that.
    void forgetFiles() override { _source.forgetFiles(); }

    /// Says that any files and folders can have changed, so that all modules are read again.
    void filesChanged();

    /// Says that only some files have changed.
    /// @param paths The files and folders that are new, different or gone. If one of them is not a module
    /// that
    ///              is kept, or reached through a link, it can hide or replace any of these, so all are
    ///              forgotten then.
    void filesChanged(std::span<std::filesystem::path const> paths);

    /// Says that the text of a file is another one, but that it is where it was. So nothing else can be found
    /// in its place, and all other modules stay.
    /// @param path The file; nothing happens if it is not kept.
    void textChanged(std::filesystem::path const& path);

  private:
    /// The name in the import and the importing file, in its canonical folder.
    using Import = std::pair<std::string, std::filesystem::path>;

    ModuleSource& _source;
    std::map<Import, std::expected<LoadedModule, ImportError>> _kept;
};

} // namespace endo::frontend
