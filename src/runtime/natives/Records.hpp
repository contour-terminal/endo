// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>

/// Built-in types of Endo that the native functions pass, as far as no other header has them.
namespace endo::runtime::natives
{

/// A number of bytes.
struct Size
{
    int64_t bytes = 0; ///< How many.
};

/// A duration.
struct TimeSpan
{
    int64_t milliseconds = 0; ///< Its length.
};

/// The permissions of a file, as on Unix.
struct FileMode
{
    int64_t bits = 0; ///< All of them.
};

/// A text in Markdown.
struct Markdown
{
    std::string content; ///< The text.
};

/// A suggestion for the command line.
struct Completion
{
    std::string text;        ///< What to insert.
    std::string description; ///< Says shortly what it is; can be empty.
    std::string detail;      ///< Explains it; can be empty.
    [[nodiscard]] bool operator==(Completion const&) const = default;
};

/// An open file.
struct FileHandle
{
    int64_t number = 0; ///< A Files::Handle.
};

/// A port that takes requests.
struct Server
{
    int64_t number = 0; ///< See Connections::listen().
};

/// A client that waits for its answer.
struct Connection
{
    int64_t number = 0; ///< See Connections::next().
};

} // namespace endo::runtime::natives
