// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cctype>
#include <ranges>
#include <string_view>

#include <platform/EnvironmentBlock.hpp>

namespace endo::platform
{

bool environmentNamesEqual(std::string_view a, std::string_view b, EnvNameCase nameCase) noexcept
{
    if (nameCase == EnvNameCase::Sensitive)
        return a == b;
    return std::ranges::equal(
        a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

std::optional<std::string> OverlayEnvironment::get(std::string_view name) const
{
    // The last binding of a name wins, as it does in mergeEnvironment().
    auto const bindings = std::ranges::find_last_if(
        _overlay, [&](auto const& entry) { return environmentNamesEqual(entry.first, name, _nameCase); });
    if (!bindings.empty())
        return bindings.front().second;
    return _base.get(name);
}

namespace
{
    [[nodiscard]] std::string_view entryName(std::string_view entry) noexcept
    {
        return entry.substr(0, entry.find('='));
    }
} // namespace

std::vector<std::string> mergeEnvironment(std::span<std::string const> base,
                                          EnvironmentOverlay const& overlay,
                                          EnvNameCase nameCase)
{
    auto result = std::vector<std::string> {};
    result.reserve(base.size() + overlay.size());

    for (auto const& entry: base)
    {
        auto const overridden =
            !entry.starts_with('=') && std::ranges::any_of(overlay, [&](auto const& binding) {
                return environmentNamesEqual(entryName(entry), binding.first, nameCase);
            });
        if (!overridden)
            result.push_back(entry);
    }

    // A name bound more than once (`FOO` and `Foo` on Windows) keeps only its last binding.
    for (auto const& [index, binding]: std::views::enumerate(overlay))
    {
        auto const& [name, value] = binding;
        auto const later = overlay | std::views::drop(index + 1);
        if (std::ranges::any_of(
                later, [&](auto const& other) { return environmentNamesEqual(other.first, name, nameCase); }))
            continue;
        result.push_back(std::string { name }.append(1, '=').append(value));
    }

    if (nameCase == EnvNameCase::Insensitive)
        std::ranges::stable_sort(result, [](std::string const& a, std::string const& b) {
            return std::ranges::lexicographical_compare(
                entryName(a), entryName(b), [](unsigned char x, unsigned char y) {
                    return std::tolower(x) < std::tolower(y);
                });
        });

    return result;
}

} // namespace endo::platform
