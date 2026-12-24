// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Sha256.hpp>
#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <frontend/prompt/PromptTypes.hpp>

/// @file ConfigTrust.hpp
/// Which directory configs the user has allowed to run.

namespace endo::engine
{

/// What the user has decided about a directory config.
enum class TrustDecision : uint8_t
{
    Denied,
    Allowed,
};

/// Stands for the texts of a directory config and of the modules that it needs.
using ConfigHash = core::Sha256::Digest;

/// @param folder The folder of the config, as in configPath().
/// @param files What ResolvedConfig::files() gives, in this order.
/// @return A hash of the paths, relative to the folder, of the texts, and of where each import leads. The
///         length of each is part of it, so that no text can move from one file into another.
[[nodiscard]] ConfigHash hashOf(std::filesystem::path const& folder,
                                std::span<frontend::NeededFile const> files);

/// @param files The file system.
/// @param config An absolute path of a config.
/// @return The path by which it is trusted. Links in its folder are resolved, but not the config itself if it
/// is
///         one: a link to a config that is allowed elsewhere is not allowed, as it would run in another
///         folder.
[[nodiscard]] std::filesystem::path configPath(core::platform::FileSystem const& files,
                                               std::filesystem::path const& config);

/// A decision, and what it is about.
struct TrustEntry
{
    ConfigHash hash {};        ///< The texts that the user has decided about; for no others does it count.
    TrustDecision decision {}; ///< The decision.
    bool operator==(TrustEntry const&) const = default;
};

/// A decision, for people.
struct ListedTrust
{
    std::string config;        ///< The path of the config, in UTF-8. Can have control characters.
    TrustDecision decision {}; ///< The decision.
    bool operator==(ListedTrust const&) const = default;
};

/// Keeps the decisions of the user. Every path is one of configPath(). Errors are texts for people.
class TrustStore
{
  public:
    TrustStore() = default;
    TrustStore(TrustStore const&) = delete;
    TrustStore(TrustStore&&) = delete;
    TrustStore& operator=(TrustStore const&) = delete;
    TrustStore& operator=(TrustStore&&) = delete;
    virtual ~TrustStore() = default;

    /// @param config The path of a config.
    /// @return The decision about it, if there is one; or why that is not known.
    [[nodiscard]] virtual std::expected<std::optional<TrustEntry>, std::string> find(
        std::filesystem::path const& config) const = 0;

    /// Keeps a decision, in place of an earlier one about the same config.
    /// @param config The path of the config.
    /// @param entry The decision.
    [[nodiscard]] virtual std::expected<void, std::string> keep(std::filesystem::path const& config,
                                                                TrustEntry const& entry) = 0;

    /// Forgets the decision about a config, if there is one.
    /// @param config The path of the config, which need not exist any more.
    /// @return Whether there was one.
    [[nodiscard]] virtual std::expected<bool, std::string> forget(std::filesystem::path const& config) = 0;

    /// @return All decisions, sorted by path. Those that cannot be read are left out, as they do not count.
    [[nodiscard]] virtual std::expected<std::vector<ListedTrust>, std::string> list() const = 0;
};

/// Keeps each decision in a file of its own, whose name is a hash of the path. So shells that run at the same
/// time do not lose each other's decisions, and each file is replaced as a whole.
class TrustFolder final: public TrustStore
{
  public:
    /// @param files The file system; must outlive this object.
    /// @param folder Where the files are. It is made when it is needed.
    TrustFolder(core::platform::FileSystem const& files, std::filesystem::path folder);

    [[nodiscard]] std::expected<std::optional<TrustEntry>, std::string> find(
        std::filesystem::path const& config) const override;
    [[nodiscard]] std::expected<void, std::string> keep(std::filesystem::path const& config,
                                                        TrustEntry const& entry) override;
    [[nodiscard]] std::expected<bool, std::string> forget(std::filesystem::path const& config) override;
    [[nodiscard]] std::expected<std::vector<ListedTrust>, std::string> list() const override;

  private:
    /// @return The file that has the decision about a config.
    [[nodiscard]] std::filesystem::path fileOf(std::filesystem::path const& config) const;

    core::platform::FileSystem const* _files; ///< Never null.
    std::filesystem::path _folder;
};

} // namespace endo::engine
