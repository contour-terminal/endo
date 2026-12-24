// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace endo::test
{

/// Execution mode for a test file.
enum class TestMode : std::uint8_t
{
    Execute,    ///< Full pipeline: parse -> IR -> codegen -> execute
    IROnly,     ///< Parse and generate IR only, no execution
    ParseOnly,  ///< Parse only, no IR generation
    Structured, ///< Execute with pre-populated structured command state
    Shell,      ///< Execute through a real Shell instance (for script/module e2e tests)
    Wasm,       ///< Compile to WebAssembly and execute under wasmtime
    Isoline,    ///< Check and run a program in the strict language on Isoline
    Prompt,     ///< Type the lines into a session of the prompt on Isoline
};

/// Parsed metadata and source from an .endo test file.
struct TestFile
{
    std::filesystem::path path;                   ///< Absolute path to the .endo file
    std::string relativePath;                     ///< Path relative to test root (for display)
    std::string description;                      ///< Human-readable description (defaults to filename)
    std::vector<std::string> expectedOutput;      ///< Expected output lines (joined with \n)
    int64_t expectedExitCode = 0;                 ///< Expected exit code (default: 0)
    std::vector<std::string> expectedErrors;      ///< Expected compilation error substrings
    std::vector<std::string> expectedParseErrors; ///< The same for errors of the strict parser
    std::vector<std::string> expectedWarnings;    ///< The same for warnings; the program runs all the same
    TestMode mode = TestMode::Execute;            ///< Execution mode
    std::optional<std::string> skipReason;        ///< If set, test is skipped with this reason
    /// The only systems that the test is for: `posix` or `windows`. All if not set. Only for the isoline
    /// mode.
    std::optional<std::string> onlyOn;
    std::string source; ///< Source code (everything after metadata)
    /// The whole file with its directives, and an empty line for each line of an auxiliary file and its
    /// markers.
    std::string wholeSource;
    std::vector<std::string> sessionPrompts; ///< For session tests: source split at separator
    bool isSessionTest = false;              ///< True if session-separator was specified
    /// Whether the test starts `endo`, which has to be the one of this build. Only for the isoline mode.
    bool needsEndo = false;
    std::vector<std::pair<std::string, std::string>> mockEnv;        ///< Mock environment variables
    std::vector<std::pair<std::string, std::string>> mockWhichPaths; ///< Mock which paths
    /// The fixed files and processes that the test sees, in the isoline mode: `structured`, see MockSystem.
    std::optional<std::string> mockSystem;
    std::optional<std::string> mockCwd;                           ///< Mock working directory for pwd
    std::vector<std::pair<std::string, std::string>> expectedEnv; ///< Expected env vars after execution
    /// The terminal `clip` talks to in shell mode: osc52 (if not set), osc5522, deny, silent or none.
    std::optional<std::string> mockClipboard;
    std::vector<std::string> expectedClipboard;         ///< Expected clipboard lines (joined with \n)
    std::optional<std::string> expectedClipboardType;   ///< Expected MIME type of the last copy
    std::optional<std::string> expectedClipboardTarget; ///< Expected selection: clipboard or primary
    bool expectNonEmptyOutput = false;                  ///< Assert output is non-empty (no exact match)
    std::vector<std::string> expectExprs; ///< Endo expressions to evaluate against output (_ = trimmed
                                          ///< output); every expression must evaluate to true
    bool unusedValueDetection = false;    ///< Enable unused value detection during IR generation
    std::vector<std::string> modulePaths; ///< Additional module search paths

    /// Auxiliary source files embedded in test (for multi-file module tests).
    /// Each pair is (filename, content). Written to a temp dir at execution time.
    std::vector<std::pair<std::string, std::string>> auxiliaryFiles;

    /// External source files to load as session prompts before the test source.
    /// Paths are relative to the project source root (ENDO_SOURCE_DIR).
    std::vector<std::string> sourceFiles;

    /// In the isoline mode, the kind of file of the user's session that the test counts as: init,
    /// directory-config or completer. Without one it is a script.
    std::optional<std::string> sessionFile;
};

/// Parses an .endo test file into its metadata directives and source code.
class TestFileParser
{
  public:
    /// Parses the file at the given path.
    ///
    /// @param filePath     Absolute path to the .endo file
    /// @param relativePath Path relative to test root (for display and default description)
    /// @return Parsed test file, or std::nullopt on read failure
    [[nodiscard]] static std::optional<TestFile> parse(std::filesystem::path const& filePath,
                                                       std::string const& relativePath);
};

} // namespace endo::test
