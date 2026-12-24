// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileUri.hpp>
#include <core/platform/GlobMatch.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/tui/TerminalProtocols.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <format>
#include <ranges>
#include <regex>
#include <utility>

#include <commands/GrepCommand.hpp>
#include <commands/InlineArgParser.hpp>

namespace endo::grep
{

namespace
{

    constexpr auto BinaryCheckSize = size_t { 8192 };

    // ANSI color codes matching GNU grep defaults
    constexpr auto ColorFilename = std::string_view { "\033[35m" };   // magenta
    constexpr auto ColorLineNumber = std::string_view { "\033[32m" }; // green
    constexpr auto ColorMatch = std::string_view { "\033[01;31m" };   // bold red
    constexpr auto ColorSeparator = std::string_view { "\033[36m" };  // cyan
    constexpr auto ColorReset = std::string_view { "\033[m" };

    /// Escapes regex metacharacters for fixed-string matching.
    std::string escapeRegex(std::string_view pattern)
    {
        std::string result;
        result.reserve(pattern.size() * 2);
        for (auto const ch: pattern)
        {
            switch (ch)
            {
                case '.':
                case '^':
                case '$':
                case '|':
                case '(':
                case ')':
                case '[':
                case ']':
                case '{':
                case '}':
                case '*':
                case '+':
                case '?':
                case '\\': result += '\\'; [[fallthrough]];
                default: result += ch;
            }
        }
        return result;
    }

    /// Parses a numeric argument from a string.
    std::expected<int, std::string> parseNumericArg(std::string_view value, std::string_view optionName)
    {
        int result = 0;
        auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
        if (ec != std::errc {} || ptr != value.data() + value.size())
            return std::unexpected(std::format("{}: invalid argument '{}'", optionName, value));
        if (result < 0)
            return std::unexpected(std::format("{}: invalid argument '{}'", optionName, value));
        return result;
    }

    /// Extracts the value part from a --option=value argument.
    std::string_view extractLongOptValue(std::string_view arg)
    {
        auto const pos = arg.find('=');
        if (pos == std::string_view::npos)
            return {};
        return arg.substr(pos + 1);
    }

    /// Checks if a directory entry matches include/exclude glob filters.
    bool matchesFilters(std::filesystem::path const& filePath, GrepOptions const& opts)
    {
        auto const filename = filePath.filename().string();

        // Check include patterns (if any specified, file must match at least one)
        if (!opts.includeGlobs.empty())
        {
            auto const matches = std::ranges::any_of(opts.includeGlobs, [&](auto const& glob) {
                return core::platform::globMatchFilename(filename, glob);
            });
            if (!matches)
                return false;
        }

        // Check exclude patterns
        if (std::ranges::any_of(opts.excludeGlobs, [&](auto const& glob) {
                return core::platform::globMatchFilename(filename, glob);
            }))
            return false;

        return true;
    }

    /// Checks if a directory should be excluded based on --exclude-dir patterns.
    bool isExcludedDir(std::filesystem::path const& dirPath, GrepOptions const& opts)
    {
        auto const dirname = dirPath.filename().string();
        return std::ranges::any_of(opts.excludeDirs, [&](auto const& pattern) {
            return core::platform::globMatchFilename(dirname, pattern);
        });
    }

} // namespace

std::expected<GrepOptions, std::string> parseGrepArgs(std::span<commands::CommandWord const> args)
{
    GrepOptions opts;
    bool doubleDash = false;
    bool patternFromPositional = false;

    for (size_t i = 0; i < args.size(); ++i)
    {
        auto const& word = args[i];
        auto const& arg = word.text;

        // After --, everything is a pattern (first) or file
        if (doubleDash)
        {
            if (!patternFromPositional && opts.patterns.empty())
            {
                opts.patterns.push_back(arg);
                patternFromPositional = true;
            }
            else
            {
                opts.files.push_back(arg);
            }
            continue;
        }

        if (word.isEndOfOptions())
        {
            doubleDash = true;
            continue;
        }

        if (word.is("--help"))
        {
            opts.showHelp = true;
            return opts;
        }

        // Long options with = syntax
        if (word.isOption() && (arg.starts_with("--color=") || arg.starts_with("--colour=")))
        {
            auto const value = extractLongOptValue(arg);
            if (value == "always")
                opts.colorMode = ColorMode::Always;
            else if (value == "never")
                opts.colorMode = ColorMode::Never;
            else if (value == "auto")
                opts.colorMode = ColorMode::Auto;
            else
                return std::unexpected(std::format("grep: invalid argument '{}' for '--color'", value));
            continue;
        }

        if (word.is("--color") || word.is("--colour"))
        {
            opts.colorMode = ColorMode::Always;
            continue;
        }

        if (word.isOption() && arg.starts_with("--include="))
        {
            opts.includeGlobs.emplace_back(extractLongOptValue(arg));
            continue;
        }

        if (word.isOption() && arg.starts_with("--exclude="))
        {
            opts.excludeGlobs.emplace_back(extractLongOptValue(arg));
            continue;
        }

        if (word.isOption() && arg.starts_with("--exclude-dir="))
        {
            opts.excludeDirs.emplace_back(extractLongOptValue(arg));
            continue;
        }

        if (word.isOption() && arg.starts_with("--regexp="))
        {
            opts.patterns.emplace_back(extractLongOptValue(arg));
            continue;
        }

        if (word.isOption() && arg.starts_with("--max-count="))
        {
            auto const value = extractLongOptValue(arg);
            auto const parsed = parseNumericArg(value, "--max-count");
            if (!parsed.has_value())
                return std::unexpected(parsed.error());
            opts.maxCount = *parsed;
            continue;
        }

        if (word.is("--recursive"))
        {
            opts.recursive = true;
            continue;
        }

        if (word.is("--quiet") || word.is("--silent"))
        {
            opts.quiet = true;
            continue;
        }

        if (word.isOption() && arg.starts_with("--after-context="))
        {
            auto const parsed = parseNumericArg(extractLongOptValue(arg), "--after-context");
            if (!parsed.has_value())
                return std::unexpected(parsed.error());
            opts.afterContext = *parsed;
            continue;
        }

        if (word.isOption() && arg.starts_with("--before-context="))
        {
            auto const parsed = parseNumericArg(extractLongOptValue(arg), "--before-context");
            if (!parsed.has_value())
                return std::unexpected(parsed.error());
            opts.beforeContext = *parsed;
            continue;
        }

        if (word.isOption() && arg.starts_with("--context="))
        {
            auto const parsed = parseNumericArg(extractLongOptValue(arg), "--context");
            if (!parsed.has_value())
                return std::unexpected(parsed.error());
            opts.bothContext = *parsed;
            continue;
        }

        // Short options (can be combined, e.g. -inr)
        if (commands::isShortOptions(word))
        {
            for (size_t j = 1; j < arg.size(); ++j)
            {
                switch (arg[j])
                {
                    case 'F': opts.fixedStrings = true; break;
                    case 'E': opts.extendedRegex = true; break;
                    case 'i': opts.ignoreCase = true; break;
                    case 'w': opts.wordRegexp = true; break;
                    case 'x': opts.lineRegexp = true; break;
                    case 'c': opts.countOnly = true; break;
                    case 'l': opts.filesWithMatches = true; break;
                    case 'L': opts.filesWithoutMatch = true; break;
                    case 'n': opts.lineNumbers = true; break;
                    case 'o': opts.onlyMatching = true; break;
                    case 'v': opts.invertMatch = true; break;
                    case 'q': opts.quiet = true; break;
                    case 's': opts.suppressErrors = true; break;
                    case 'r':
                    case 'R': opts.recursive = true; break;
                    case 'H': opts.filenameMode = FilenameMode::Always; break;
                    case 'h': opts.filenameMode = FilenameMode::Never; break;
                    case 'I': opts.skipBinary = true; break;
                    case 'e': {
                        // -e takes the next argument as the pattern
                        // If there are more characters in this combined flag, they are the pattern
                        if (j + 1 < arg.size())
                        {
                            opts.patterns.emplace_back(arg.substr(j + 1));
                            j = arg.size(); // consumed rest of this arg
                        }
                        else
                        {
                            if (i + 1 >= args.size())
                                return std::unexpected("grep: option requires an argument -- 'e'");
                            opts.patterns.push_back(args[++i].text);
                        }
                        break;
                    }
                    case 'A': {
                        std::string_view numStr;
                        if (j + 1 < arg.size())
                        {
                            numStr = std::string_view(arg).substr(j + 1);
                            j = arg.size();
                        }
                        else
                        {
                            if (i + 1 >= args.size())
                                return std::unexpected("grep: option requires an argument -- 'A'");
                            numStr = args[++i].text;
                        }
                        auto const parsed = parseNumericArg(numStr, "-A");
                        if (!parsed.has_value())
                            return std::unexpected(parsed.error());
                        opts.afterContext = *parsed;
                        break;
                    }
                    case 'B': {
                        std::string_view numStr;
                        if (j + 1 < arg.size())
                        {
                            numStr = std::string_view(arg).substr(j + 1);
                            j = arg.size();
                        }
                        else
                        {
                            if (i + 1 >= args.size())
                                return std::unexpected("grep: option requires an argument -- 'B'");
                            numStr = args[++i].text;
                        }
                        auto const parsed = parseNumericArg(numStr, "-B");
                        if (!parsed.has_value())
                            return std::unexpected(parsed.error());
                        opts.beforeContext = *parsed;
                        break;
                    }
                    case 'C': {
                        std::string_view numStr;
                        if (j + 1 < arg.size())
                        {
                            numStr = std::string_view(arg).substr(j + 1);
                            j = arg.size();
                        }
                        else
                        {
                            if (i + 1 >= args.size())
                                return std::unexpected("grep: option requires an argument -- 'C'");
                            numStr = args[++i].text;
                        }
                        auto const parsed = parseNumericArg(numStr, "-C");
                        if (!parsed.has_value())
                            return std::unexpected(parsed.error());
                        opts.bothContext = *parsed;
                        break;
                    }
                    case 'm': {
                        std::string_view numStr;
                        if (j + 1 < arg.size())
                        {
                            numStr = std::string_view(arg).substr(j + 1);
                            j = arg.size();
                        }
                        else
                        {
                            if (i + 1 >= args.size())
                                return std::unexpected("grep: option requires an argument -- 'm'");
                            numStr = args[++i].text;
                        }
                        auto const parsed = parseNumericArg(numStr, "-m");
                        if (!parsed.has_value())
                            return std::unexpected(parsed.error());
                        opts.maxCount = *parsed;
                        break;
                    }
                    default: return std::unexpected(std::format("grep: invalid option -- '{}'", arg[j]));
                }
            }
            continue;
        }

        // As a pattern, it would search for something that nobody asked for.
        if (word.isOption() && arg.starts_with("--"))
            return std::unexpected(std::format("grep: unrecognized option '{}'", arg));

        // Positional arguments: first is the pattern, rest are files
        if (!patternFromPositional && opts.patterns.empty())
        {
            opts.patterns.push_back(arg);
            patternFromPositional = true;
        }
        else
        {
            opts.files.push_back(arg);
        }
    }

    if (opts.showHelp)
        return opts;

    if (opts.patterns.empty())
        return std::unexpected(std::string("grep: no pattern specified"));

    // GNU grep: -r implies -H (always show filenames) unless -h was explicitly given
    if (opts.recursive && opts.filenameMode == FilenameMode::Auto)
        opts.filenameMode = FilenameMode::Always;

    return opts;
}

std::expected<std::regex, std::string> buildRegex(GrepOptions const& opts)
{
    // Build combined pattern from all -e patterns
    std::string combined;
    // macOS libc++ does not yet provide std::views::enumerate (C++23).
#if defined(__cpp_lib_ranges_enumerate) && __cpp_lib_ranges_enumerate >= 202302L
    for (auto const& [idx, pat]: std::views::enumerate(opts.patterns))
#else
    for (size_t idx = 0; auto const& pat: opts.patterns)
#endif
    {
        if (idx > 0)
            combined += '|';

        auto processed = opts.fixedStrings ? escapeRegex(pat) : pat;

        if (opts.wordRegexp)
        {
            processed.insert(0, "\\b");
            processed += "\\b";
        }

        if (opts.lineRegexp)
        {
            processed.insert(0, "^");
            processed += "$";
        }

        combined += processed;
#if !defined(__cpp_lib_ranges_enumerate) || __cpp_lib_ranges_enumerate < 202302L
        ++idx;
#endif
    }

    // Wrap multiple alternatives in a group to keep correct precedence
    if (opts.patterns.size() > 1 && !opts.wordRegexp && !opts.lineRegexp)
        combined = "(?:" + combined + ")";

    auto flags = std::regex::ECMAScript;
    if (opts.ignoreCase)
        flags |= std::regex::icase;

    try
    {
        return std::regex(combined, flags);
    }
    catch (std::regex_error const& e)
    {
        return std::unexpected(std::format("grep: invalid regular expression: {}", e.what()));
    }
    catch (...)
    {
        return std::unexpected(std::string("grep: invalid regular expression"));
    }
}

bool isBinaryFile(core::platform::FileSystem const& fs, std::filesystem::path const& path)
{
    // Open through the injected FileSystem so binary detection works against any
    // backend (e.g. InMemoryFileSystem in tests), consistent with collectFiles.
    auto stream = fs.openRead(path);
    // Not binary -- unreadable, which is a different thing. Reporting it as binary makes
    // the caller skip the file silently, so `grep -I pattern unreadable.txt` said nothing at
    // all while the same command without -I reported the reason. Saying "not binary" lets
    // the caller's own open fail and explain itself.
    if (!stream)
        return false;

    auto& in = **stream;
    auto buffer = std::array<char, BinaryCheckSize> {};
    in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    auto const bytesRead = static_cast<size_t>(in.gcount());

    return std::any_of(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(bytesRead), [](char c) {
        return c == '\0';
    });
}

std::vector<std::filesystem::path> collectFiles(core::platform::FileSystem const& fs,
                                                GrepOptions const& opts,
                                                ErrorWriter const& errWriter,
                                                bool& hasError,
                                                commands::StopCheck& stop)
{
    namespace stdfs = std::filesystem;
    std::vector<stdfs::path> result;

    // Expands one directory root recursively via the FileSystem's lazy coroutine
    // walk, applying grep's include/exclude filters. Returns false if the walk
    // was interrupted (Ctrl+C), so the caller can stop early.
    auto const recurseInto = [&](stdfs::path const& root) -> bool {
        for (auto const& entry: fs.walkDirectoryRecursive(root))
        {
            if (stop())
                return false;
            if (!entry.isRegularFile)
                continue;

            // Check parent directories (relative to the root) against --exclude-dir.
            auto const rel = entry.path.lexically_relative(root);
            auto excluded = false;
            for (auto const& component: rel)
            {
                if (component == rel.filename())
                    break;
                if (isExcludedDir(component, opts))
                {
                    excluded = true;
                    break;
                }
            }
            if (excluded || !matchesFilters(entry.path, opts))
                continue;
            result.push_back(entry.path);
        }
        return true;
    };

    if (opts.files.empty())
    {
        // No file arguments: recurse the current directory (-r) or read stdin (caller).
        if (opts.recursive)
            recurseInto(".");
        return result;
    }

    for (auto const& fileArg: opts.files)
    {
        auto const path = stdfs::path(fileArg);

        if (!fs.exists(path))
        {
            if (!opts.suppressErrors)
                errWriter(std::format("grep: {}: No such file or directory\n", fileArg));
            hasError = true;
            continue;
        }

        if (fs.isDirectory(path))
        {
            if (opts.recursive)
            {
                if (!recurseInto(path))
                    return result; // interrupted
            }
            else
            {
                if (!opts.suppressErrors)
                    errWriter(std::format("grep: {}: Is a directory\n", fileArg));
                hasError = true;
            }
            continue;
        }

        if (fs.isRegularFile(path))
        {
            if (!matchesFilters(path, opts))
                continue;
            result.push_back(path);
        }
    }

    return result;
}

FilenamePrefix::FilenamePrefix(std::string_view filename, GrepRenderOptions const& render):
    _filename(filename), _useColor(render.useColor)
{
    if (!render.useHyperlinks || filename.empty())
        return;

    // Resolve the path and build the URI up to (but not including) the fragment, once. Only the
    // `#line` suffix varies per output line, so per-line work reduces to appending digits.
    auto const uri =
        core::platform::absolutePath(filename, render.baseDirectory)
            .transform([&](std::string const& path) { return core::platform::fileUri(path, render.uriHost); })
            .value_or(std::string {});
    if (uri.empty())
        return;

    _linkOpenPrefix = std::string { core::tui::protocols::HyperlinkOpenPrefix };
    _linkOpenPrefix += uri;
}

void FilenamePrefix::appendTo(std::string& out, int lineNumber) const
{
    auto const linked = !_linkOpenPrefix.empty();
    if (linked)
    {
        out += _linkOpenPrefix;
        if (lineNumber > 0)
        {
            out += '#';
            out += std::to_string(lineNumber);
        }
        out += core::tui::protocols::StringTerminator;
    }
    if (_useColor)
        out += ColorFilename;
    out += _filename;
    if (_useColor)
        out += ColorReset;
    if (linked)
        out += core::tui::protocols::HyperlinkClose;
}

std::string FilenamePrefix::render() const
{
    auto out = std::string {};
    appendTo(out);
    return out;
}

LineSearch::LineSearch(std::regex const& regex,
                       GrepOptions const& opts,
                       std::string_view filename,
                       bool showFilename,
                       GrepRenderOptions const& render,
                       OutputWriter writer):
    _regex { &regex },
    _options { &opts },
    _showFilename { showFilename },
    _useColor { render.useColor },
    // An empty name disables the prefix, and saves resolving a URI that is never written. Note -l and -L
    // write the name whatever showFilename says.
    _prefix { !opts.quiet && (showFilename || opts.filesWithMatches || opts.filesWithoutMatch)
                  ? filename
                  : std::string_view {},
              render },
    _writer { std::move(writer) }
{
}

bool LineSearch::writesLines() const noexcept
{
    return !_options->quiet && !_options->countOnly && !_options->filesWithMatches
           && !_options->filesWithoutMatch;
}

bool LineSearch::add(std::string_view line)
{
    ++_number;
    auto const isFull = [this] {
        return _options->maxCount > 0 && _matches >= _options->maxCount;
    };
    // Behind the last match that -m allows, lines are only context.
    auto const isMatch =
        !isFull()
        && std::regex_search(line.data(), line.data() + line.size(), *_regex) != _options->invertMatch;
    if (isMatch)
        ++_matches;

    if (!writesLines())
    {
        auto const needsAll = _options->countOnly && !_options->quiet;
        return needsAll ? !isFull() : _matches == 0;
    }

    if (isMatch)
    {
        for (auto const& [number, text]: _earlier)
            writeLine(number, text, LineKind::Context);
        _earlier.clear();
        writeLine(_number, line, LineKind::Match);
        _contextLeft = _options->effectiveAfterContext();
    }
    else if (_contextLeft > 0)
    {
        --_contextLeft;
        writeLine(_number, line, LineKind::Context);
    }
    else if (auto const wanted = _options->effectiveBeforeContext(); wanted > 0)
    {
        _earlier.push_back({ .number = _number, .text = std::string { line } });
        if (std::cmp_greater(_earlier.size(), wanted))
            _earlier.pop_front();
    }
    return _isWritable && (!isFull() || _contextLeft > 0);
}

bool LineSearch::finish()
{
    if (_options->quiet)
        return _matches > 0;
    if (_options->countOnly)
    {
        auto output = std::string {};
        if (_showFilename)
        {
            _prefix.appendTo(output);
            output += ':';
        }
        write(output + std::to_string(_matches) + "\n");
    }
    // Only one of them counts if both are given.
    else if (_options->filesWithMatches ? _matches > 0 : _options->filesWithoutMatch && _matches == 0)
    {
        write(_prefix.render() + "\n");
    }
    return _matches > 0;
}

void LineSearch::write(std::string_view text)
{
    _isWritable = _isWritable && _writer(text);
}

void LineSearch::writeLine(int number, std::string_view line, LineKind kind)
{
    auto const hasContext = _options->effectiveBeforeContext() > 0 || _options->effectiveAfterContext() > 0;
    if (hasContext && _lastWritten > 0 && number > _lastWritten + 1)
        write(_useColor ? std::format("{}--{}\n", ColorSeparator, ColorReset) : std::string { "--\n" });
    _lastWritten = number;

    auto const isMatch = kind == LineKind::Match;
    if (_options->onlyMatching && isMatch)
    {
        writeMatches(number, line);
        return;
    }

    auto const separator = isMatch ? ':' : '-';
    auto output = std::string {};
    auto const appendSeparator = [&] {
        output += _useColor ? std::format("{}{}{}", ColorSeparator, separator, ColorReset)
                            : std::string { separator };
    };
    if (_showFilename)
    {
        _prefix.appendTo(output, number);
        appendSeparator();
    }
    if (_options->lineNumbers)
    {
        output +=
            _useColor ? std::format("{}{}{}", ColorLineNumber, number, ColorReset) : std::to_string(number);
        appendSeparator();
    }
    if (_useColor && isMatch && !_options->invertMatch)
        output += colorized(line);
    else
        output += line;
    output += '\n';
    write(output);
}

void LineSearch::writeMatches(int number, std::string_view line)
{
    auto const* position = line.data();
    auto const* const end = line.data() + line.size();
    auto match = std::cmatch {};
    while (_isWritable && position != end && std::regex_search(position, end, match, *_regex))
    {
        if (match[0].first == match[0].second)
        {
            // `x*` also matches the nothing between two other characters.
            position = match[0].second == end ? end : match[0].second + 1;
            continue;
        }
        auto output = std::string {};
        if (_showFilename)
        {
            _prefix.appendTo(output, number);
            output += ':';
        }
        if (_options->lineNumbers)
            output += _useColor ? std::format("{}{}{}:", ColorLineNumber, number, ColorReset)
                                : std::format("{}:", number);
        output += _useColor ? std::format("{}{}{}", ColorMatch, match.str(), ColorReset) : match.str();
        output += '\n';
        write(output);
        position = match[0].second;
    }
}

std::string LineSearch::colorized(std::string_view line) const
{
    auto result = std::string {};
    auto const* position = line.data();
    auto const* const end = line.data() + line.size();
    auto match = std::cmatch {};
    while (position != end && std::regex_search(position, end, match, *_regex))
    {
        result.append(position, match[0].first);
        result += std::format("{}{}{}", ColorMatch, match.str(), ColorReset);
        position = match[0].second;
        if (match[0].first == match[0].second && position != end)
            result += *position++;
    }
    return result.append(position, end);
}

} // namespace endo::grep
