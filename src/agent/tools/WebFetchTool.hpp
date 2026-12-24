// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <http/HttpClient.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <unordered_map>

#include <agent/tools/AgentTool.hpp>

namespace endo::http
{
class HttpClient;
} // namespace endo::http

namespace endo::agent
{

/// Configuration for the web fetch tool.
struct WebFetchConfig
{
    size_t maxContentSize = 512 * 1024;         ///< Max response body size (512 KB).
    std::chrono::seconds requestTimeout { 30 }; ///< HTTP request timeout.
    std::chrono::minutes cacheTtl { 15 };       ///< In-memory URL cache TTL.
    size_t maxOutputLength = 30'000;            ///< Default max_length for returned content.
};

/// Tool for fetching web page content and converting it to readable text.
///
/// Input: { url: string (required), max_length?: int }
/// - url: URL to fetch (http:// auto-upgraded to https://).
/// - max_length: Max characters in returned content (default: 30000).
///
/// Converts HTML to markdown, pretty-prints JSON, and returns other content as-is.
/// Does not follow a redirect: it tells the new address, which needs a call and a question of its own.
/// Includes a 15-minute in-memory cache.
class WebFetchTool final: public AgentTool
{
  public:
    /// @brief Constructs a web fetch tool.
    /// @param httpClient HTTP client for making requests.
    /// @param config Configuration for timeouts, limits, and caching.
    WebFetchTool(http::HttpClient const& httpClient, WebFetchConfig const& config);

    [[nodiscard]] auto name() const noexcept -> std::string_view override;
    [[nodiscard]] auto definition() const -> ToolDefinition override;
    [[nodiscard]] auto execute(nlohmann::json const& arguments)
        -> std::expected<ToolResult, ToolError> override;

    /// The address tells the server whatever the agent puts into it, so each one is asked about.
    [[nodiscard]] auto riskLevel() const noexcept -> ToolRisk override { return ToolRisk::Unknown; }

    /// @brief Makes the request for an address.
    /// @param url The address.
    /// @param config The limits.
    /// @return A request that follows no redirect.
    [[nodiscard]] static auto requestFor(std::string url, WebFetchConfig const& config) -> http::HttpRequest;

    /// @brief Tells the agent about a redirect.
    /// @param response What a server has answered.
    /// @return The new address, as an error of the tool; nothing if the response is no redirect.
    [[nodiscard]] static auto redirectIn(http::HttpResponse const& response) -> std::optional<ToolResult>;

    /// @brief Converts HTML content to simplified markdown.
    /// @param html The HTML source to convert.
    /// @return Markdown-formatted text.
    [[nodiscard]] static auto htmlToMarkdown(std::string_view html) -> std::string;

  private:
    /// @brief Finds a header in an HTTP response.
    /// @param headers The response headers.
    /// @param wanted The name of the header, in lower case.
    /// @return Its value (e.g., "text/html"), or empty if not found.
    [[nodiscard]] static auto headerValue(std::vector<std::string> const& headers, std::string_view wanted)
        -> std::string;

    /// A cached fetch result.
    struct CacheEntry
    {
        std::string content;
        std::chrono::steady_clock::time_point expiry;
    };

    http::HttpClient const& _httpClient;
    WebFetchConfig const& _config;
    std::unordered_map<std::string, CacheEntry> _cache;
};

} // namespace endo::agent
