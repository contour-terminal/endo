// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <utility>
#include <variant>

#include <libunicode/utf8.h>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The number of bytes of the character at the start of @p text, or 0 if there is none in UTF-8.
    std::size_t characterSize(std::string_view text)
    {
        auto state = unicode::utf8_decoder_state {};
        auto size = std::size_t { 0 };
        for (auto const byte: text.substr(0, 4))
        {
            ++size;
            auto const result = unicode::from_utf8(state, static_cast<uint8_t>(byte));
            if (std::holds_alternative<unicode::Success>(result))
                return size;
            if (std::holds_alternative<unicode::Invalid>(result))
                return 0;
        }
        return 0;
    }

    /// The number of bytes at the start of @p text up to the first wrong one.
    std::size_t validSize(std::string_view text)
    {
        auto size = std::size_t { 0 };
        while (size < text.size())
        {
            // Most text is ASCII, which needs no decoder.
            auto const next = static_cast<uint8_t>(text[size]) < 0x80 ? std::size_t { 1 }
                                                                      : characterSize(text.substr(size));
            if (next == 0)
                break;
            size += next;
        }
        return size;
    }
} // namespace

bool isValidUtf8(std::string_view text)
{
    return validSize(text) == text.size();
}

std::string toValidUtf8(std::string text)
{
    auto rest = std::string_view { text };
    auto valid = validSize(rest);
    if (valid == rest.size())
        return text;
    auto result = std::string {};
    while (valid < rest.size())
    {
        result += rest.substr(0, valid);
        result += "\uFFFD";
        rest.remove_prefix(valid + 1);
        valid = validSize(rest);
    }
    result += rest;
    return result;
}

std::optional<std::filesystem::path> toSystemPath(std::string_view text)
{
    if (text.contains('\0'))
        return std::nullopt;
    auto path = core::pathFromUtf8(text);
    if (!path)
        return std::nullopt;
    return *std::move(path);
}

std::string fromSystemPath(std::filesystem::path const& path)
{
    return toValidUtf8(core::pathToUtf8(path));
}

std::expected<std::filesystem::path, std::string> currentDirectory(
    core::platform::WorkingDirectory const& directory)
{
    try
    {
        return directory.currentDirectory();
    }
    catch (std::filesystem::filesystem_error const& error)
    {
        return std::unexpected(
            toValidUtf8(std::format("cannot find the working directory: {}", error.code().message())));
    }
}

} // namespace endo::runtime::natives
