// SPDX-License-Identifier: Apache-2.0
#include <charconv>
#include <cstddef>
#include <format>
#include <system_error>

#include <verifier/Messages.hpp>

namespace endo::verifier
{

std::string messageOf(std::string_view text)
{
    return std::format("{}\n{}", text.size(), text);
}

std::optional<std::string> MessageReader::next()
{
    // Longer than any length can be.
    constexpr auto MostDigits = std::size_t { 18 };
    auto const end = _bytes.find('\n');
    if (_isBroken || (end == std::string::npos && _bytes.size() <= MostDigits))
        return std::nullopt;
    auto const digits = _bytes.substr(0, end);
    auto size = std::size_t { 0 };
    auto const* const last = digits.data() + digits.size();
    auto const [stop, error] = std::from_chars(digits.data(), last, size);
    if (digits.empty() || digits.size() > MostDigits || error != std::errc {} || stop != last)
    {
        _isBroken = true;
        return std::nullopt;
    }
    if (_bytes.size() - end - 1 < size)
        return std::nullopt;
    auto text = _bytes.substr(end + 1, size);
    _bytes.erase(0, end + 1 + size);
    return text;
}

} // namespace endo::verifier
