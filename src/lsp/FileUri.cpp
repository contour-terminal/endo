// SPDX-License-Identifier: Apache-2.0
#include <lsp/FileUri.hpp>

#include <core/Utf8Path.hpp>

#include <charconv>
#include <cstddef>
#include <string>
#include <system_error>

namespace endo::lsp
{

std::filesystem::path pathFromUri(std::string_view uri)
{
    constexpr auto Scheme = std::string_view { "file://" };
    if (!uri.starts_with(Scheme))
        return {};
    uri.remove_prefix(Scheme.size());
    uri = uri.substr(0, uri.find_first_of("?#"));
    auto text = std::string {};
    while (!uri.empty())
    {
        auto length = std::size_t { 1 };
        auto character = uri.front();
        if (auto byte = unsigned { 0 }; character == '%' && uri.size() > 2)
            if (auto const [end, error] = std::from_chars(uri.data() + 1, uri.data() + 3, byte, 16);
                error == std::errc {} && end == uri.data() + 3)
            {
                character = static_cast<char>(byte);
                length = 3;
            }
        text += character;
        uri.remove_prefix(length);
    }
    // RFC 8089 has no difference between this name and none.
    constexpr auto ThisComputer = std::string_view { "localhost/" };
    if (text.starts_with(ThisComputer))
        text.erase(0, ThisComputer.size() - 1);
    // `file:///C:/x` is `C:/x`, and `file://host/x` is `//host/x`.
    if (text.size() > 2 && text[0] == '/' && text[2] == ':')
        text.erase(0, 1);
    else if (!text.starts_with('/'))
        text.insert(0, "//");
    return core::pathFromUtf8(text).value_or(std::filesystem::path {});
}

} // namespace endo::lsp
