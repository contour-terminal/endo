// SPDX-License-Identifier: Apache-2.0
#include "PersistentHistory.hpp"

#include <core/tui/completer/FuzzyMatch.hpp>
#include <core/tui/completer/SmartCaseMatch.hpp>

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <ranges>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>

#include "RequiredPaths.hpp"

namespace endo
{

namespace
{

    /// Component-aware ancestry test: returns true when @p descendant is inside
    /// @p ancestor (or equal to it). Both inputs must already be in the same
    /// canonical form (either both absolute or both home-relative `~/...`).
    [[nodiscard]] bool pathIsAncestor(std::string_view ancestor, std::string_view descendant)
    {
        if (ancestor.empty() || descendant.empty())
            return false;
        if (ancestor == descendant)
            return true;
        if (descendant.size() <= ancestor.size())
            return false;
        if (!descendant.starts_with(ancestor))
            return false;
        // Require a path boundary after the prefix so `/home/foo` does not match `/home/foobar`.
        // Treat the bare tilde specially: `~` as ancestor of `~/x` has no intermediate `/`.
        return descendant[ancestor.size()] == '/' || (ancestor == "~" && descendant.starts_with("~/"));
    }

} // namespace

PersistentHistory::PersistentHistory(core::platform::FileSystem const& fs, size_t maxSize):
    PersistentHistory(fs, core::LiveEnvironment {}, maxSize)
{
}

PersistentHistory::PersistentHistory(core::platform::FileSystem const& fs,
                                     core::Environment const& environment,
                                     size_t maxSize):
    _fs(fs),
    _filePath(defaultHistoryPath(environment)),
    _home { environment.get("HOME") },
    _otherFile { environment.get("HISTFILE") },
    _maxSize(maxSize)
{
    _richEntries.reserve(std::min(maxSize, size_t { 256 }));
}

std::filesystem::path PersistentHistory::defaultHistoryPath(core::Environment const& environment)
{
#if defined(_WIN32)
    if (auto const localAppData = environment.get("LOCALAPPDATA"))
        return std::filesystem::path(*localAppData) / "endo" / "state" / "history.yml";
    return std::filesystem::path("history.yml");
#else
    if (auto const home = environment.get("HOME"))
        return std::filesystem::path(*home) / ".local" / "state" / "endo" / "history.yml";
    return std::filesystem::path("history.yml");
#endif
}

void PersistentHistory::setFilePath(std::filesystem::path path)
{
    _filePath = std::move(path);
}

void PersistentHistory::load()
{
    if (auto stored = storedEntries())
    {
        _richEntries = *std::move(stored);
        rebuildEntriesCache();
    }
}

std::optional<std::vector<HistoryEntry>> PersistentHistory::storedEntries()
{
    if (!_fs.exists(_filePath))
        return std::nullopt;

    try
    {
        auto content = _fs.readFile(_filePath);
        if (!content)
            return std::nullopt;
        if (_known && _known->text == *content)
            return _known->entries;

        auto const root = YAML::Load(*content);
        if (!root["entries"])
            return std::nullopt;

        auto const entriesNode = root["entries"];
        if (!entriesNode.IsSequence())
            return std::nullopt;

        auto entries = std::vector<HistoryEntry> {};
        entries.reserve(entriesNode.size());

        for (auto const& node: entriesNode)
        {
            if (!node["cmd"])
                continue;

            auto entry = HistoryEntry {};
            entry.command = node["cmd"].as<std::string>();

            if (node["ts"])
            {
                auto const ts = node["ts"].as<int64_t>();
                entry.lastExecuted = std::chrono::system_clock::from_time_t(static_cast<std::time_t>(ts));
            }
            else
            {
                entry.lastExecuted = std::chrono::system_clock::now();
            }

            if (node["count"])
                entry.executionCount = node["count"].as<uint32_t>();

            if (node["cwd"])
                entry.cwd = node["cwd"].as<std::string>();

            if (node["paths"] && node["paths"].IsSequence())
            {
                entry.requiredPaths.reserve(node["paths"].size());
                for (auto const& p: node["paths"])
                    entry.requiredPaths.push_back(p.as<std::string>());
            }

            entry.persisted = true;
            entries.push_back(std::move(entry));
        }

        _known = FileContent { .text = *std::move(content), .entries = entries };
        return entries;
    }
    catch (YAML::Exception const&)
    {
        return std::nullopt;
    }
}

void PersistentHistory::autoImportIfEmpty()
{
    // Only import if our history file does not exist
    if (_fs.exists(_filePath))
        return;

    // Try fish first, then zsh, then bash
#if !defined(_WIN32)
    if (!_home)
        return;

    auto const& homePath = *_home;

    // Fish
    auto const fishPath = homePath / ".local" / "share" / "fish" / "fish_history";
    if (_fs.exists(fishPath))
    {
        if (importFish(fishPath) > 0)
        {
            write(_richEntries);
            return;
        }
    }

    // Zsh
    auto zshPath = std::filesystem::path {};
    if (_otherFile)
        zshPath = *_otherFile;
    else
        zshPath = homePath / ".zsh_history";

    if (_fs.exists(zshPath))
    {
        if (importZsh(zshPath) > 0)
        {
            write(_richEntries);
            return;
        }
    }

    // Bash
    auto bashPath = std::filesystem::path {};
    if (_otherFile)
        bashPath = *_otherFile;
    else
        bashPath = homePath / ".bash_history";

    if (_fs.exists(bashPath))
    {
        if (importBash(bashPath) > 0)
        {
            write(_richEntries);
            return;
        }
    }
#endif
}

void PersistentHistory::add(std::string entry, HistoryAddContext context)
{
    trimInPlace(entry);
    if (entry.empty())
        return;

    // Search for existing entry
    auto const it =
        std::ranges::find_if(_richEntries, [&entry](auto const& e) { return e.command == entry; });

    if (it != _richEntries.end())
    {
        // Update existing entry. Fold in newer context if the caller supplied any —
        // otherwise keep the stored values so "legacy" callers don't clobber them.
        it->executionCount++;
        it->lastExecuted = std::chrono::system_clock::now();
        if (!context.cwd.empty())
            it->cwd = std::move(context.cwd);
        if (!context.requiredPaths.empty())
            it->requiredPaths = std::move(context.requiredPaths);

        // Move to end (most recent)
        auto updated = std::move(*it);
        _richEntries.erase(it);
        _richEntries.push_back(std::move(updated));
        _lastAddedIndex = _richEntries.size() - 1;
    }
    else
    {
        // New entry — not persisted until markLastResult(0)
        evictIfNeeded(_richEntries);

        _richEntries.push_back(HistoryEntry {
            .command = std::move(entry),
            .lastExecuted = std::chrono::system_clock::now(),
            .executionCount = 1,
            .persisted = false,
            .cwd = std::move(context.cwd),
            .requiredPaths = std::move(context.requiredPaths),
        });
        _lastAddedIndex = _richEntries.size() - 1;
    }

    rebuildEntriesCache();
}

void PersistentHistory::markLastResult(int exitCode)
{
    if (!_lastAddedIndex || *_lastAddedIndex >= _richEntries.size())
        return;

    auto& entry = _richEntries[*_lastAddedIndex];

    // A command that is already in the history stays there, also if it fails or is ended with Ctrl-C.
    if (exitCode != 0 && !entry.persisted)
        return;
    entry.persisted = true;
    store(entry);
}

void PersistentHistory::store(HistoryEntry& entry)
{
    auto stored = storedEntries();
    if (!stored)
    {
        write(_richEntries);
        return;
    }

    if (auto const it = std::ranges::find(*stored, entry.command, &HistoryEntry::command);
        it != stored->end())
    {
        entry.executionCount = it->executionCount + 1;
        stored->erase(it);
    }
    evictIfNeeded(*stored);
    stored->push_back(entry);
    write(*std::move(stored));
}

std::vector<std::string> const& PersistentHistory::entries() const
{
    return _entries;
}

size_t PersistentHistory::size() const
{
    return _richEntries.size();
}

size_t PersistentHistory::maxSize() const
{
    return _maxSize;
}

void PersistentHistory::clear()
{
    _richEntries.clear();
    _entries.clear();
    _lastAddedIndex.reset();
    write(_richEntries);
}

std::vector<std::string_view> PersistentHistory::search(std::string_view prefix, size_t maxResults) const
{
    auto results = std::vector<std::string_view> {};
    results.reserve(std::min(maxResults, _richEntries.size()));

    // Search from newest to oldest (reverse order)
    for (auto it = _richEntries.rbegin(); it != _richEntries.rend() && results.size() < maxResults; ++it)
    {
        if (core::tui::completer::SmartCaseMatch::matchesPrefix(it->command, prefix))
        {
            // Entries are unique in _richEntries, no dedup needed
            results.emplace_back(it->command);
        }
    }

    return results;
}

std::vector<History::FuzzySearchResult> PersistentHistory::searchFuzzy(
    std::string_view prefix, size_t maxResults, FuzzySearchOptions const& options) const
{
    auto results = std::vector<FuzzySearchResult> {};
    results.reserve(std::min(maxResults * 2, _richEntries.size()));

    auto fuzzyConfig = core::tui::completer::FuzzyConfig {};
    auto const minThreshold = fuzzyConfig.minMatchThreshold;

    // CWD ranking bonuses — exact must outrank maxRecencyBonus so same-CWD entries
    // beat fresh unrelated ones; ancestor is a gentler tiebreaker.
    constexpr auto MaxRecencyBonus = 200;
    constexpr auto ExactCwdBonus = 300;
    constexpr auto AncestorCwdBonus = 150;

    // Canonicalize the current CWD once; comparison against stored cwd stays a cheap string op.
    auto const currentCwdCanonical = options.currentCwd.empty()
                                         ? std::string {}
                                         : canonicalizeForHistory(options.currentCwd, options.home);

    // Existence cache: required-paths validation may revisit the same path across
    // candidates; a scratch cache keeps cost bounded to one FS probe per unique path.
    auto existenceCache = std::unordered_map<std::string, bool> {};
    auto const pathExists = [&](std::string const& stored) {
        auto const [iter, inserted] = existenceCache.try_emplace(stored, false);
        if (inserted)
            iter->second = options.fs->exists(expandForLookup(stored, options.home));
        return iter->second;
    };

    // Collect all matches from newest to oldest
    auto const total = static_cast<int>(_richEntries.size());
    auto position = 0;
    for (auto it = _richEntries.rbegin(); it != _richEntries.rend(); ++it, ++position)
    {
        // Check prefix match first
        auto const isPrefixMatch = core::tui::completer::SmartCaseMatch::matchesPrefix(it->command, prefix);
        auto fuzzyResult = core::tui::completer::FuzzyMatchResult {};
        auto isFuzzyMatch = false;

        if (!isPrefixMatch && !prefix.empty())
        {
            fuzzyResult = core::tui::completer::FuzzyMatch::matchSmartCase(it->command, prefix);
            auto const textLen = core::tui::completer::FuzzyMatch::countGraphemes(it->command);
            isFuzzyMatch =
                fuzzyResult.matches
                && (fuzzyResult.quality(textLen) >= minThreshold || fuzzyResult.isContiguousSubstring());
        }

        if (!isPrefixMatch && !isFuzzyMatch)
            continue;

        // Required-paths validation: suppress entries whose referenced paths no longer exist.
        if (options.validateRequiredPaths && options.fs != nullptr && !it->requiredPaths.empty())
        {
            auto const allExist = std::ranges::all_of(it->requiredPaths, pathExists);
            if (!allExist)
                continue;
        }

        // Recency bonus: scaled to fixed range [0, maxRecencyBonus], newest gets highest
        auto const recencyBonus = total > 0 ? MaxRecencyBonus * (total - position) / total : 0;

        // Frequency bonus: small tiebreaker, recency dominates
        auto const frequencyBonus =
            static_cast<int>(std::min(static_cast<uint32_t>(it->executionCount * 2), uint32_t { 50 }));

        // CWD bonus: exact match > ancestor match > unrelated/unknown.
        auto cwdBonus = 0;
        if (!currentCwdCanonical.empty() && !it->cwd.empty())
        {
            if (it->cwd == currentCwdCanonical)
                cwdBonus = ExactCwdBonus;
            else if (pathIsAncestor(it->cwd, currentCwdCanonical))
                cwdBonus = AncestorCwdBonus;
        }

        auto score = 0;
        auto matchPositions = std::vector<size_t> {};

        if (isPrefixMatch)
        {
            score = core::tui::completer::SmartCaseMatch::adjustScore(100, it->command, prefix);
            score += fuzzyConfig.prefixMatchBonus + recencyBonus + frequencyBonus + cwdBonus;
        }
        else
        {
            score = core::tui::completer::FuzzyMatch::calculateScore(
                50, it->command, prefix, fuzzyResult, fuzzyConfig);
            score += recencyBonus + frequencyBonus + cwdBonus;
            matchPositions = std::move(fuzzyResult.positions);
        }

        results.push_back(FuzzySearchResult { .entry = it->command,
                                              .positions = std::move(matchPositions),
                                              .score = score,
                                              .isPrefixMatch = isPrefixMatch });
    }

    // Sort by score descending
    std::ranges::sort(results, [](auto const& a, auto const& b) { return a.score > b.score; });

    // Trim to maxResults
    if (results.size() > maxResults)
        results.resize(maxResults);

    return results;
}

void PersistentHistory::write(std::vector<HistoryEntry> entries)
{
    std::erase_if(entries, [](auto const& entry) { return !entry.persisted; });

    // Create parent directories
    auto const parentDir = _filePath.parent_path();
    if (!parentDir.empty())
        if (!_fs.createDirectories(parentDir))
            return;

    // Serialize to YAML
    auto emitter = YAML::Emitter {};
    emitter << YAML::BeginMap;
    emitter << YAML::Key << "version" << YAML::Value << 2;
    emitter << YAML::Key << "entries" << YAML::Value << YAML::BeginSeq;

    for (auto const& entry: entries)
    {
        auto const ts =
            std::chrono::duration_cast<std::chrono::seconds>(entry.lastExecuted.time_since_epoch()).count();

        emitter << YAML::BeginMap;
        emitter << YAML::Key << "cmd" << YAML::Value << entry.command;
        emitter << YAML::Key << "ts" << YAML::Value << ts;
        emitter << YAML::Key << "count" << YAML::Value << entry.executionCount;
        if (!entry.cwd.empty())
            emitter << YAML::Key << "cwd" << YAML::Value << entry.cwd;
        if (!entry.requiredPaths.empty())
        {
            emitter << YAML::Key << "paths" << YAML::Value << YAML::BeginSeq;
            for (auto const& p: entry.requiredPaths)
                emitter << p;
            emitter << YAML::EndSeq;
        }
        emitter << YAML::EndMap;
    }

    emitter << YAML::EndSeq;
    emitter << YAML::EndMap;

    // Atomic write: write to .tmp, then rename
    auto const tmpPath = std::filesystem::path(_filePath.string() + ".tmp");
    auto content = std::string(emitter.c_str()) + '\n';
    if (!_fs.writeFile(tmpPath, content))
        return;

    if (_fs.rename(tmpPath, _filePath))
        _known = FileContent { .text = std::move(content), .entries = std::move(entries) };
}

void PersistentHistory::rebuildEntriesCache()
{
    _entries.clear();
    _entries.reserve(_richEntries.size());
    for (auto const& entry: _richEntries)
        _entries.push_back(entry.command);
}

void PersistentHistory::evictIfNeeded(std::vector<HistoryEntry>& entries) const
{
    if (entries.size() < _maxSize)
        return;

    // Remove the oldest persisted entry with the lowest execution count
    auto worstIt = entries.end();
    auto worstScore = std::numeric_limits<int64_t>::max();

    for (auto it = entries.begin(); it != entries.end(); ++it)
    {
        // Combine recency (index) and frequency for eviction scoring
        auto const age = static_cast<int64_t>(std::distance(entries.begin(), it));
        auto const score = (static_cast<int64_t>(it->executionCount) * 1000) + age;
        if (score < worstScore)
        {
            worstScore = score;
            worstIt = it;
        }
    }

    if (worstIt != entries.end())
        entries.erase(worstIt);
}

size_t PersistentHistory::importFish(std::filesystem::path const& path)
{
    auto const fileContent = _fs.readFile(path);
    if (!fileContent)
        return 0;

    auto commands = std::vector<std::pair<std::string, std::time_t>> {};
    auto currentCmd = std::string {};
    auto currentTs = std::time_t { 0 };

    auto iss = std::istringstream(*fileContent);
    auto line = std::string {};
    while (std::getline(iss, line))
    {
        if (line.starts_with("- cmd: "))
        {
            // Save previous command
            if (!currentCmd.empty())
                commands.emplace_back(std::move(currentCmd), currentTs);

            currentCmd = line.substr(7); // len("- cmd: ") == 7
            currentTs = 0;
        }
        else if (line.starts_with("  when: "))
        {
            try
            {
                currentTs = std::stol(line.substr(8)); // len("  when: ") == 8
            }
            catch (...)
            {
                currentTs = 0;
            }
        }
    }
    // Don't forget the last entry
    if (!currentCmd.empty())
        commands.emplace_back(std::move(currentCmd), currentTs);

    // Import most recent 1000
    auto const startIdx = commands.size() > 1000 ? commands.size() - 1000 : size_t { 0 };

    auto imported = size_t { 0 };
    for (auto i = startIdx; i < commands.size(); ++i)
    {
        auto& [cmd, ts] = commands[i];
        if (cmd.empty())
            continue;

        // Dedup
        auto const exists =
            std::ranges::any_of(_richEntries, [&cmd](auto const& e) { return e.command == cmd; });
        if (exists)
            continue;

        _richEntries.push_back(HistoryEntry {
            .command = std::move(cmd),
            .lastExecuted =
                ts > 0 ? std::chrono::system_clock::from_time_t(ts) : std::chrono::system_clock::now(),
            .executionCount = 1,
            .persisted = true,
        });
        ++imported;
    }

    rebuildEntriesCache();
    return imported;
}

size_t PersistentHistory::importZsh(std::filesystem::path const& path)
{
    auto const fileContent = _fs.readFile(path);
    if (!fileContent)
        return 0;

    auto commands = std::vector<std::pair<std::string, std::time_t>> {};
    auto iss = std::istringstream(*fileContent);
    auto line = std::string {};

    while (std::getline(iss, line))
    {
        if (line.empty())
            continue;

        auto cmd = std::string {};
        auto ts = std::time_t { 0 };

        // Extended format: ": timestamp:duration;command"
        if (line.starts_with(": "))
        {
            auto const semicolon = line.find(';');
            if (semicolon != std::string::npos && semicolon + 1 < line.size())
            {
                cmd = line.substr(semicolon + 1);
                try
                {
                    // Parse timestamp between ": " and ":"
                    auto const colon = line.find(':', 2);
                    if (colon != std::string::npos)
                        ts = std::stol(line.substr(2, colon - 2));
                }
                catch (...)
                {
                    ts = 0;
                }
            }
        }
        else
        {
            // Plain text format
            cmd = line;
        }

        if (!cmd.empty())
            commands.emplace_back(std::move(cmd), ts);
    }

    // Import most recent 1000
    auto const startIdx = commands.size() > 1000 ? commands.size() - 1000 : size_t { 0 };

    auto imported = size_t { 0 };
    for (auto i = startIdx; i < commands.size(); ++i)
    {
        auto& [cmd, ts] = commands[i];
        if (cmd.empty())
            continue;

        auto const exists =
            std::ranges::any_of(_richEntries, [&cmd](auto const& e) { return e.command == cmd; });
        if (exists)
            continue;

        _richEntries.push_back(HistoryEntry {
            .command = std::move(cmd),
            .lastExecuted =
                ts > 0 ? std::chrono::system_clock::from_time_t(ts) : std::chrono::system_clock::now(),
            .executionCount = 1,
            .persisted = true,
        });
        ++imported;
    }

    rebuildEntriesCache();
    return imported;
}

size_t PersistentHistory::importBash(std::filesystem::path const& path)
{
    auto const fileContent = _fs.readFile(path);
    if (!fileContent)
        return 0;

    auto commands = std::vector<std::string> {};
    auto iss = std::istringstream(*fileContent);
    auto line = std::string {};

    while (std::getline(iss, line))
    {
        // Skip timestamp lines (bash HISTTIMEFORMAT)
        if (line.starts_with('#'))
            continue;
        if (!line.empty())
            commands.push_back(std::move(line));
    }

    // Import most recent 1000
    auto const startIdx = commands.size() > 1000 ? commands.size() - 1000 : size_t { 0 };

    auto imported = size_t { 0 };
    for (auto i = startIdx; i < commands.size(); ++i)
    {
        auto& cmd = commands[i];
        if (cmd.empty())
            continue;

        auto const exists =
            std::ranges::any_of(_richEntries, [&cmd](auto const& e) { return e.command == cmd; });
        if (exists)
            continue;

        _richEntries.push_back(HistoryEntry {
            .command = std::move(cmd),
            .lastExecuted = std::chrono::system_clock::now(),
            .executionCount = 1,
            .persisted = true,
        });
        ++imported;
    }

    rebuildEntriesCache();
    return imported;
}

} // namespace endo
