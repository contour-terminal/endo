// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <istream>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <nlohmann/json.hpp>

namespace endo::lsp
{

/// Finds modules in the file system, but takes the text of those that are open in the editor from there.
class OpenModules final: public frontend::ModuleSource
{
  public:
    /// @param files Finds the modules; must outlive this object.
    explicit OpenModules(frontend::ModuleSource& files): _files { files } {}

    /// Sets the text of an open file.
    void set(std::filesystem::path const& path, std::string text);

    /// Goes back to the text on the disk.
    void remove(std::filesystem::path const& path);

    [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override;
    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override;
    [[nodiscard]] std::vector<std::string> namesIn(std::string_view folder,
                                                   std::filesystem::path const& importer) override;
    void forgetFiles() override;

  private:
    frontend::ModuleSource& _files;
    std::map<std::filesystem::path, std::string> _texts; ///< By the canonical path.
};

/// The language server for the strict language: diagnostics, hover, completion, definitions and formatting.
/// It takes the place of LspServer when the strict language does, and announces nothing that it does not
/// have.
///
/// It speaks JSON-RPC 2.0 over two streams. Documents are sent as a whole at each change. A change is skipped
/// if a newer one of the same document already waits.
class StrictLspServer
{
  public:
    /// @param input Where the messages of the editor come from; must outlive this object. run() reads it in
    ///              another thread, so it must not be tied to the output.
    /// @param output Where the answers go; must outlive this object.
    /// @param files The file system with the modules; must outlive this object.
    /// @param searchPaths The folders where modules are looked for besides that of the importing file.
    /// @param version The version of Endo, which the editor is told.
    /// @param effects Whether effects and endings are checked.
    StrictLspServer(std::istream& input,
                    std::ostream& output,
                    core::platform::FileSystem const& files,
                    std::vector<std::filesystem::path> searchPaths,
                    std::string_view version,
                    frontend::EffectChecks effects = frontend::DefaultEffectChecks);

    /// Answers messages until the editor ends the connection.
    /// @return 0 if it asked for the shutdown before, or else 1.
    [[nodiscard]] int run();

  private:
    /// An open document.
    struct Document
    {
        std::filesystem::path path;  ///< Its file; empty if it has none.
        frontend::Analysis analysis; ///< What is known about its present text.
        std::optional<int> version; ///< That of the text, as the editor counts; nothing if it did not say it.
    };

    using Json = nlohmann::json;

    /// How a message is answered.
    struct RequestRule;
    struct NotificationRule;

    /// How far the connection is.
    enum class Stage : uint8_t
    {
        Connected,    ///< The editor has not introduced itself.
        Initialized,  ///< Requests are answered.
        ShuttingDown, ///< The editor has asked for the end.
        Ended,        ///< There are no more messages.
    };

    void dispatch(Json const& message);
    [[nodiscard]] Json answer(Json const& id, std::string const& method, Json const& params);

    [[nodiscard]] Json initialize(Json const& params);
    [[nodiscard]] Json shutdown(Json const& params);
    [[nodiscard]] Json hover(Json const& params);
    [[nodiscard]] Json codeAction(Json const& params);
    [[nodiscard]] Json definition(Json const& params);
    [[nodiscard]] Json completion(Json const& params);
    [[nodiscard]] Json resolveCompletion(Json const& params);
    [[nodiscard]] Json formatting(Json const& params);

    void initialized(Json const& params);
    void exit(Json const& params);
    void didOpen(Json const& params);
    void didChange(Json const& params);
    void didSave(Json const& params);
    void didClose(Json const& params);
    void didChangeWatchedFiles(Json const& params);

    /// Analyses a document with a new text, and those that import it.
    void update(std::string const& uri, std::string text, std::optional<int> version);
    /// Analyses all open documents again, after files have changed.
    void updateAll();
    void analyse(std::string const& uri,
                 std::filesystem::path const& path,
                 std::string text,
                 std::optional<int> version);
    /// @return Changes of one document as the editor takes them, with its version if possible.
    [[nodiscard]] Json editOf(std::string const& uri, Document const& document, Json edits) const;
    void publish(std::string const& uri, Json diagnostics);
    /// @return The document that a request is about; null if it is not open.
    [[nodiscard]] Document const* documentOf(Json const& params) const;
    /// @return The URI of a file, as the editor calls it if it is open.
    [[nodiscard]] std::string uriOf(std::filesystem::path const& path) const;

    std::istream& _input;
    std::ostream& _output;
    frontend::Catalogue const& _catalogue;
    frontend::FileModuleSource _files;
    std::string _version;
    OpenModules _modules;
    frontend::Analyzer _analyzer;
    std::map<std::string, Document> _documents; ///< By the URI.
    Stage _stage = Stage::Connected;
    bool _canWatchFiles = false; ///< Whether the editor can tell which files have changed.
    bool _takesVersions = false; ///< Whether a change can say for which version of a document it is.
};

} // namespace endo::lsp
