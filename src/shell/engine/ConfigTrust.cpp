// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <commands/SystemText.hpp>
#include <nlohmann/json.hpp>

namespace endo::engine
{

namespace
{
    constexpr std::string_view FileEnding = ".json";

    /// How many names are tried for a file that is being written.
    constexpr auto MostTemporaryFiles = 100;

    /// The names of the decisions, in files and for people.
    struct DecisionName
    {
        TrustDecision decision;
        std::string_view name;
    };

    constexpr auto DecisionNames = std::array {
        DecisionName { .decision = TrustDecision::Denied, .name = "denied" },
        DecisionName { .decision = TrustDecision::Allowed, .name = "allowed" },
    };

    [[nodiscard]] std::string_view nameOf(TrustDecision decision)
    {
        for (auto const& row: DecisionNames)
            if (row.decision == decision)
                return row.name;
        std::unreachable();
    }

    [[nodiscard]] std::optional<TrustDecision> decisionOf(std::string_view name)
    {
        for (auto const& row: DecisionNames)
            if (row.name == name)
                return row.decision;
        return std::nullopt;
    }

    /// @return The bytes of a path as the system has them. They differ for any two paths, also if these are
    /// not Unicode.
    [[nodiscard]] std::span<std::byte const> bytesOf(std::filesystem::path const& path)
    {
        return std::as_bytes(std::span { path.native() });
    }

    void addSized(core::Sha256& hasher, std::span<std::byte const> bytes)
    {
        auto const size = std::bit_cast<std::array<std::byte, sizeof(uint64_t)>>(uint64_t { bytes.size() });
        hasher.update(std::span<std::byte const> { size });
        hasher.update(bytes);
    }

    [[nodiscard]] std::string toHex(ConfigHash const& hash)
    {
        auto text = std::string {};
        for (auto const byte: hash)
            text += std::format("{:02x}", std::to_integer<unsigned>(byte));
        return text;
    }

    /// What a file has.
    struct Record
    {
        std::string config; ///< See ListedTrust::config.
        std::string hash;   ///< As toHex() writes it.
        TrustDecision decision {};
    };

    [[nodiscard]] std::string toText(Record const& record)
    {
        return nlohmann::json {
            { "config", record.config }, { "sha256", record.hash }, { "decision", nameOf(record.decision) }
        }.dump(2)
               + '\n';
    }

    /// @return Nothing if this is not what toText() writes.
    [[nodiscard]] std::optional<Record> toRecord(std::string_view text)
    {
        auto const json = nlohmann::json::parse(text, nullptr, /*allow_exceptions=*/false);
        if (!json.is_object())
            return std::nullopt;
        auto const textAt = [&](std::string_view key) -> std::optional<std::string> {
            auto const found = json.find(key);
            if (found == json.end() || !found->is_string())
                return std::nullopt;
            return found->get<std::string>();
        };
        auto config = textAt("config");
        auto hash = textAt("sha256");
        auto const decision = textAt("decision").and_then(decisionOf);
        if (!config || !hash || !decision)
            return std::nullopt;
        return Record { .config = *std::move(config), .hash = *std::move(hash), .decision = *decision };
    }

    [[nodiscard]] std::optional<ConfigHash> toHash(std::string_view text)
    {
        constexpr auto Digits = std::string_view { "0123456789abcdef" };
        auto hash = ConfigHash {};
        if (text.size() != 2 * hash.size() || text.find_first_not_of(Digits) != std::string_view::npos)
            return std::nullopt;
        for (auto const [index, digit]: std::views::enumerate(text))
        {
            auto& byte = hash.at(static_cast<std::size_t>(index) / 2);
            byte = (byte << 4) | static_cast<std::byte>(Digits.find(digit));
        }
        return hash;
    }
} // namespace

ConfigHash hashOf(std::filesystem::path const& folder, std::span<frontend::NeededFile const> files)
{
    auto hasher = core::Sha256 {};
    auto const addPath = [&](std::filesystem::path const& path) {
        // Empty on another drive.
        auto relative = path.lexically_relative(folder);
        if (relative.empty())
            relative = path;
        addSized(hasher, bytesOf(relative.make_preferred()));
    };
    // All members by name, so that a new one does not compile before it is in the hash too.
    for (auto const& [path, text, location, imports]: files)
    {
        addPath(path);
        addSized(hasher, std::as_bytes(std::span { text }));
        addPath(location);
        auto const count =
            std::bit_cast<std::array<std::byte, sizeof(uint64_t)>>(uint64_t { imports.size() });
        hasher.update(std::span<std::byte const> { count });
        for (auto const& [name, found, target]: imports)
        {
            addSized(hasher, std::as_bytes(std::span { name }));
            addPath(found);
            addPath(target);
        }
    }
    return hasher.finish();
}

std::filesystem::path configPath(core::platform::FileSystem const& files, std::filesystem::path const& config)
{
    auto const plain = config.lexically_normal();
    return files.weaklyCanonical(plain.parent_path()) / plain.filename();
}

TrustFolder::TrustFolder(core::platform::FileSystem const& files, std::filesystem::path folder):
    _files { &files }, _folder { std::move(folder) }
{
}

std::filesystem::path TrustFolder::fileOf(std::filesystem::path const& config) const
{
    return _folder / std::format("{}{}", toHex(core::Sha256::hash(bytesOf(config))), FileEnding);
}

std::expected<std::optional<TrustEntry>, std::string> TrustFolder::find(
    std::filesystem::path const& config) const
{
    auto const file = fileOf(config);
    if (!_files->exists(file))
        return std::nullopt;
    auto const text = _files->readFile(file);
    if (!text)
    {
        // Another shell may have forgotten it in between.
        if (!_files->exists(file))
            return std::nullopt;
        return std::unexpected { text.error() };
    }
    auto const record = toRecord(*text);
    auto const hash = record ? toHash(record->hash) : std::nullopt;
    if (!hash)
        return std::unexpected { std::format("'{}' is damaged", commands::fromSystemPath(file)) };
    return TrustEntry { .hash = *hash, .decision = record->decision };
}

std::expected<void, std::string> TrustFolder::keep(std::filesystem::path const& config,
                                                   TrustEntry const& entry)
{
    auto const file = fileOf(config);
    auto const content = toText({ .config = commands::fromSystemPath(config),
                                  .hash = toHex(entry.hash),
                                  .decision = entry.decision });
    // Written elsewhere first, so that nobody reads half of it. A name can be taken by another shell.
    auto const create = [&]() -> std::expected<std::filesystem::path, std::string> {
        auto failure = std::string {};
        for (auto const number: std::views::iota(0, MostTemporaryFiles))
        {
            auto temporary = file;
            temporary += std::format(".{}.tmp", number);
            auto const created = _files->createNewFile(temporary);
            if (created)
                return temporary;
            failure = created.error();
        }
        return std::unexpected { failure };
    };
    return _files->createDirectories(_folder).and_then(create).and_then(
        [&](std::filesystem::path const& temporary) {
            return _files->writeFile(temporary, content)
                .and_then([&] { return _files->syncFile(temporary); })
                .and_then([&] { return _files->replaceFile(temporary, file); })
                .or_else([&](std::string const& failure) -> std::expected<void, std::string> {
                    std::ignore = _files->remove(temporary);
                    return std::unexpected { failure };
                });
        });
}

std::expected<bool, std::string> TrustFolder::forget(std::filesystem::path const& config)
{
    auto const file = fileOf(config);
    if (!_files->exists(file))
        return false;
    return _files->remove(file);
}

std::expected<std::vector<ListedTrust>, std::string> TrustFolder::list() const
{
    if (!_files->exists(_folder))
        return std::vector<ListedTrust> {};
    return _files->listDirectory(_folder).transform([&](auto const& entries) {
        auto all = std::vector<ListedTrust> {};
        for (auto const& entry: entries)
        {
            if (!entry.isRegularFile || entry.path.extension() != FileEnding)
                continue;
            auto const text = _files->readFile(entry.path);
            if (auto record = text ? toRecord(*text) : std::nullopt)
                all.push_back({ .config = std::move(record->config), .decision = record->decision });
        }
        std::ranges::sort(all, {}, &ListedTrust::config);
        return all;
    });
}

} // namespace endo::engine
