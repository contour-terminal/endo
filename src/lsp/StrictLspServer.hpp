// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <lsp/Workspace.hpp>

#include <core/platform/FileSystem.hpp>

#include <cstddef>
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
#include <ide/CallHierarchy.hpp>
#include <ide/Occurrences.hpp>
#include <ide/OpenModules.hpp>
#include <nlohmann/json.hpp>

namespace endo::lsp
{

/// The language server. It announces nothing that it does not have.
///
/// It speaks JSON-RPC 2.0 over two streams. Documents are sent as a whole at each change. A change is skipped
/// if a newer one of the same document already waits. What it knows about a source comes from src/ide, and here
/// it is only put into the words of the protocol: what is about a document in StrictLspEditing.cpp, and what
/// leads to other places, also in other files, in StrictLspNavigation.cpp.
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

    /// What a request gives: its result, or why it cannot be done, for the user.
    using Answer = std::expected<Json, std::string>;

    /// Several files that are searched together.
    struct Project
    {
        std::vector<ide::ProjectFile> files; ///< The files, first the one that a request is about.
        std::vector<std::string> uris;       ///< Their URIs, in the same order.
    };

    [[nodiscard]] Json initialize(Json const& params);
    [[nodiscard]] Json shutdown(Json const& params);
    [[nodiscard]] Json hover(Json const& params);
    [[nodiscard]] Json codeAction(Json const& params);
    [[nodiscard]] Json definition(Json const& params);
    [[nodiscard]] Json completion(Json const& params);
    [[nodiscard]] Json resolveCompletion(Json const& params);
    [[nodiscard]] Json signatureHelp(Json const& params);
    [[nodiscard]] Json semanticTokens(Json const& params);
    [[nodiscard]] Json semanticTokensDelta(Json const& params);
    [[nodiscard]] Json semanticTokensInRange(Json const& params);
    [[nodiscard]] Json inlayHint(Json const& params);
    [[nodiscard]] Json foldingRange(Json const& params);
    [[nodiscard]] Json selectionRange(Json const& params);
    [[nodiscard]] Json formatting(Json const& params);
    [[nodiscard]] Json rangeFormatting(Json const& params);
    [[nodiscard]] Json onTypeFormatting(Json const& params);
    [[nodiscard]] Json documentSymbol(Json const& params);

    [[nodiscard]] Json typeDefinition(Json const& params);
    [[nodiscard]] Json references(Json const& params);
    [[nodiscard]] Json documentHighlight(Json const& params);
    [[nodiscard]] Answer prepareRename(Json const& params);
    [[nodiscard]] Answer rename(Json const& params);
    [[nodiscard]] Json workspaceSymbol(Json const& params);
    [[nodiscard]] Json prepareCallHierarchy(Json const& params);
    [[nodiscard]] Json incomingCalls(Json const& params);
    [[nodiscard]] Json outgoingCalls(Json const& params);
    [[nodiscard]] Json documentLink(Json const& params);
    [[nodiscard]] Json codeLens(Json const& params);
    [[nodiscard]] Json resolveCodeLens(Json const& params);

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
    /// @param edits The changes of each document, by its URI.
    /// @return The changes as the editor takes them, with the versions of the documents if possible.
    [[nodiscard]] Json editOf(std::map<std::string, Json> const& edits) const;
    void publish(std::string const& uri, Json diagnostics);
    /// @return The document that a request is about; null if it is not open.
    [[nodiscard]] Document const* documentOf(Json const& params) const;
    /// @return The URI of a file, as the editor calls it if it is open.
    [[nodiscard]] std::string uriOf(std::filesystem::path const& path) const;

    /// @return The legend for the numbers in the answers about tokens.
    [[nodiscard]] static Json semanticLegend();
    /// Remembers tokens, so that the next answer only has to tell what is new.
    /// @return The name of this answer.
    std::string rememberTokens(std::string const& uri, std::vector<int> data);

    /// Finds the files where a symbol can stand.
    /// @param uri The document that a request is about. It must be open, or belong to the workspace.
    /// @param words What a file has to have in its text, one of them; the document itself is always there.
    /// @return The files; none if there is no such document.
    [[nodiscard]] Project projectAround(std::string const& uri, std::vector<std::string> const& words);
    /// @return What is known about a document, open or not; null if it is not one of the workspace.
    [[nodiscard]] frontend::Analysis const* analysisOf(std::string const& uri);
    /// @param analysis A source that mentions something.
    /// @param uri The URI of that source.
    /// @param place Where the thing is defined.
    /// @return The same for the editor; null if the file is not known.
    [[nodiscard]] Json locationOf(frontend::Analysis const& analysis,
                                  std::string const& uri,
                                  frontend::DefinitionPlace const& place) const;
    /// @return A function for the editor, which it sends back to ask for its calls.
    /// @param analysis A source that mentions it.
    /// @param uri The URI of that source.
    [[nodiscard]] Json callItemJson(frontend::Analysis const& analysis,
                                    std::string const& uri,
                                    ide::CallItem const& item) const;

    /// The tokens that were sent last for a document.
    struct SentTokens
    {
        std::string id;        ///< The name of the answer.
        std::vector<int> data; ///< The numbers in it.
    };

    std::istream& _input;
    std::ostream& _output;
    frontend::Catalogue const& _catalogue;
    frontend::FileModuleSource _files;
    std::string _version;
    ide::OpenModules _modules;
    frontend::Analyzer _analyzer;
    Workspace _workspace; ///< Uses the ones above.
    frontend::EffectChecks _effects;
    std::map<std::string, Document> _documents;    ///< By the URI.
    std::map<std::string, SentTokens> _lastTokens; ///< By the URI.
    std::size_t _tokenAnswers = 0;                 ///< The number of answers with tokens so far.
    Stage _stage = Stage::Connected;
    bool _canWatchFiles = false;     ///< Whether the editor can tell which files have changed.
    bool _takesLabelOffsets = false; ///< Whether a parameter can be a place in the text of its function.
    bool _takesVersions = false;     ///< Whether a change can say for which version of a document it is.
};

} // namespace endo::lsp
