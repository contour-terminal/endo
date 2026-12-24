// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <functional>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/CommandWord.hpp>
#include <commands/StopCheck.hpp>

namespace endo::grep
{

/// Color output mode for grep results.
enum class ColorMode : uint8_t
{
    Never,  ///< Never colorize output
    Always, ///< Always colorize output
    Auto,   ///< Colorize when output is a terminal
};

/// Controls whether filenames are shown in output.
enum class FilenameMode : uint8_t
{
    Auto,   ///< Show when multiple files
    Always, ///< Always show (-H)
    Never,  ///< Never show (-h)
};

/// How grep decorates its output.
///
/// Grouped into one struct rather than threaded as parallel bool parameters, since the
/// decorations are resolved together at the call site and consumed together per output line.
struct GrepRenderOptions
{
    bool useColor = false;      ///< Emit SGR color sequences.
    bool useHyperlinks = false; ///< Wrap filenames in OSC 8 hyperlinks (terminal only).
    std::string uriHost;        ///< Authority for `file://` URIs, normally core::platform::hostName().
    std::string baseDirectory;  ///< Absolute directory that relative filenames resolve against.
};

/// A file's decorated name prefix, prepared once and reused across its output lines.
///
/// Everything but the line number is invariant per file, and one grep hit can print thousands of
/// lines — resolving the path and rebuilding the URI per line would repeat a path normalization
/// and a dozen allocations for each of them.
///
/// The link target is the file itself, resolved against GrepRenderOptions::baseDirectory when the
/// reported name is relative.
class FilenamePrefix
{
  public:
    /// @brief Prepares the prefix for @p filename.
    /// @param filename The file being reported; empty disables hyperlinking. Must outlive this
    ///        object, which borrows it.
    /// @param render How to decorate.
    FilenamePrefix(std::string_view filename, GrepRenderOptions const& render);

    /// @brief Appends the decorated name to @p out.
    ///
    /// A non-zero @p lineNumber becomes a URI fragment, so terminals that understand one (kitty,
    /// WezTerm, the VS Code terminal) open the file at that line; the rest ignore it.
    ///
    /// @param out Destination to append to.
    /// @param lineNumber 1-based line to target as a fragment; 0 for none.
    void appendTo(std::string& out, int lineNumber = 0) const;

    /// @brief Returns the decorated name as a fresh string, with no line fragment.
    ///
    /// For the `-l`/`-L` listings, which report a file without a line to point at. Everything
    /// that does have one appends through appendTo().
    [[nodiscard]] std::string render() const;

  private:
    std::string_view _filename;
    std::string _linkOpenPrefix; ///< OSC 8 opener up to where a `#line` fragment goes; empty = no link.
    bool _useColor = false;
};

/// All parsed grep command-line options.
struct GrepOptions
{
    std::vector<std::string> patterns;     ///< Patterns to search for (-e or positional)
    std::vector<std::string> files;        ///< Files/directories to search
    bool fixedStrings = false;             ///< -F: treat patterns as fixed strings
    bool extendedRegex = true;             ///< -E: extended regex (default)
    bool ignoreCase = false;               ///< -i: case-insensitive matching
    bool wordRegexp = false;               ///< -w: match whole words only
    bool lineRegexp = false;               ///< -x: match whole lines only
    bool countOnly = false;                ///< -c: print count of matching lines
    bool filesWithMatches = false;         ///< -l: print only filenames with matches
    bool filesWithoutMatch = false;        ///< -L: print only filenames without matches
    bool lineNumbers = false;              ///< -n: prefix output with line numbers
    bool onlyMatching = false;             ///< -o: print only the matching parts
    bool invertMatch = false;              ///< -v: invert match (select non-matching lines)
    bool quiet = false;                    ///< -q/--quiet/--silent: suppress output
    bool suppressErrors = false;           ///< -s: suppress error messages
    bool recursive = false;                ///< -r/-R/--recursive: recurse into directories
    bool skipBinary = false;               ///< -I: skip binary files
    bool showHelp = false;                 ///< --help: show help text
    int afterContext = 0;                  ///< -A NUM: lines of trailing context
    int beforeContext = 0;                 ///< -B NUM: lines of leading context
    int bothContext = 0;                   ///< -C NUM: lines of context (before + after)
    int maxCount = 0;                      ///< -m NUM: stop after NUM matches per file (0 = unlimited)
    ColorMode colorMode = ColorMode::Auto; ///< --color=auto|always|never
    FilenameMode filenameMode = FilenameMode::Auto; ///< -H/-h filename display mode
    std::vector<std::string> includeGlobs;          ///< --include=GLOB patterns
    std::vector<std::string> excludeGlobs;          ///< --exclude=GLOB patterns
    std::vector<std::string> excludeDirs;           ///< --exclude-dir=DIR patterns

    /// @return Effective after-context lines (max of -A and -C).
    [[nodiscard]] int effectiveAfterContext() const { return std::max(afterContext, bothContext); }

    /// @return Effective before-context lines (max of -B and -C).
    [[nodiscard]] int effectiveBeforeContext() const { return std::max(beforeContext, bothContext); }

    /// @return Whether to show filenames given the file count.
    [[nodiscard]] bool showFilename(size_t fileCount) const
    {
        if (filenameMode == FilenameMode::Always)
            return true;
        if (filenameMode == FilenameMode::Never)
            return false;
        return fileCount > 1;
    }
};

/// Callback type for writing output. Returns false once nobody reads it any more.
using OutputWriter = std::function<bool(std::string_view)>;

/// Callback type for writing error messages.
using ErrorWriter = std::function<void(std::string_view)>;

/// Parses grep command-line arguments into a GrepOptions struct.
/// @param args Command arguments (excluding "grep" itself).
/// @return Parsed options, or error message string.
[[nodiscard]] std::expected<GrepOptions, std::string> parseGrepArgs(
    std::span<commands::CommandWord const> args);

/// Builds a compiled regex from the parsed grep options.
/// @param opts Parsed grep options containing patterns and flags.
/// @return Compiled regex, or error message string.
[[nodiscard]] std::expected<std::regex, std::string> buildRegex(GrepOptions const& opts);

/// Checks if a file appears to be binary by scanning for null bytes.
///
/// A file that cannot be opened is reported as *not* binary: unreadable is a different
/// thing, and answering "binary" would make `-I` skip it without a word, where the caller's
/// own open fails and explains why.
///
/// @param fs FileSystem abstraction used to open the file (so it works against
///           any injected backend, not just the real on-disk filesystem).
/// @param path Path to the file to check.
/// @return true if the file appears to be binary; false if it does not, or cannot be opened.
[[nodiscard]] bool isBinaryFile(core::platform::FileSystem const& fs, std::filesystem::path const& path);

/// Collects the list of files to search based on options.
///
/// Recursion is driven through the injected FileSystem's lazy coroutine walk
/// (`walkDirectoryRecursive`), so a large tree is enumerated incrementally and
/// can be aborted between entries.
///
/// @param fs FileSystem abstraction used to test paths and walk directories.
/// @param opts Parsed grep options with files and recursion settings.
/// @param errWriter Callback for error messages.
/// @param hasError Set to true if any error occurred.
/// @param stop Asked for every entry. Once it says so, the walk ends.
/// @return Vector of file paths to search (possibly partial if stopped).
[[nodiscard]] std::vector<std::filesystem::path> collectFiles(core::platform::FileSystem const& fs,
                                                              GrepOptions const& opts,
                                                              ErrorWriter const& errWriter,
                                                              bool& hasError,
                                                              commands::StopCheck& stop);

/// Searches one file or the standard input line by line, and writes what matches as soon as it is found.
class LineSearch
{
  public:
    /// @param regex The compiled regex to match against. Must outlive this object.
    /// @param opts The grep options controlling output format. Must outlive this object.
    /// @param filename The filename for output prefixing. Must outlive this object.
    /// @param showFilename Whether to prefix output with filename.
    /// @param render How to decorate the output (colors, hyperlinks).
    /// @param writer Callback for writing output.
    LineSearch(std::regex const& regex,
               GrepOptions const& opts,
               std::string_view filename,
               bool showFilename,
               GrepRenderOptions const& render,
               OutputWriter writer);

    /// Searches the next line.
    /// @param line The line without its line break.
    /// @return Whether further lines can change anything.
    [[nodiscard]] bool add(std::string_view line);

    /// Writes what is only known at the end: the count, or the name of the file.
    /// @return Whether any line matched.
    [[nodiscard]] bool finish();

  private:
    /// Whether a line is written because it matches or because it is near one that does.
    enum class LineKind : std::uint8_t
    {
        Context,
        Match,
    };

    /// A line that is written if a later one matches.
    struct EarlierLine
    {
        int number = 0;
        std::string text;
    };

    [[nodiscard]] bool writesLines() const noexcept;
    void write(std::string_view text);
    void writeLine(int number, std::string_view line, LineKind kind);
    void writeMatches(int number, std::string_view line);
    [[nodiscard]] std::string colorized(std::string_view line) const;

    std::regex const* _regex;
    GrepOptions const* _options;
    bool _showFilename;
    bool _useColor;
    FilenamePrefix _prefix;
    OutputWriter _writer;
    std::deque<EarlierLine> _earlier; ///< The lines before this one, as many as `-B` wants.
    int _number = 0;                  ///< Of the line added last, counted from 1.
    int _lastWritten = 0;             ///< Number of the line written last; 0 if there is none.
    int _contextLeft = 0;             ///< How many of the next lines `-A` wants.
    int _matches = 0;
    bool _isWritable = true;
};

} // namespace endo::grep
