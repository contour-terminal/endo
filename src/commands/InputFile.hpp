// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <cstdint>
#include <expected>
#include <istream>
#include <memory>
#include <optional>
#include <string>

#include <commands/Context.hpp>
#include <commands/Reader.hpp>

namespace endo::commands
{

/// How far to read a file.
enum class ReadExtent : std::uint8_t
{
    /// Up to the size it has when it is opened. The command may be writing to the same file.
    CurrentSize,
    /// Also what is added later, as `tail -f` does.
    Growing,
};

/// A file that a command reads: a regular file, or a pipe or device, for which it waits so that Ctrl-C works.
class InputFile
{
  public:
    /// Opens a file.
    /// @param context The command's context. Must outlive the file.
    /// @param file The file as the user named it.
    /// @param extent How far to read it.
    /// @return The open file, or why it cannot be read.
    [[nodiscard]] static std::expected<std::unique_ptr<InputFile>, std::string> open(
        Context& context, std::string const& file, ReadExtent extent = ReadExtent::CurrentSize);

    /// Checks whether a file can be opened, and closes it again. A pipe or device is not opened, since that
    /// may work only once.
    /// @param context The command's context.
    /// @param file The file as the user named it.
    /// @return Why it cannot be read, or nothing. For a pipe or device, opening it may still fail.
    [[nodiscard]] static std::optional<std::string> whyUnreadable(Context& context, std::string const& file);

    ~InputFile();

    InputFile(InputFile const&) = delete;
    InputFile(InputFile&&) = delete;
    InputFile& operator=(InputFile const&) = delete;
    InputFile& operator=(InputFile&&) = delete;

    /// @return What is in the file.
    [[nodiscard]] LineReader& lines() noexcept { return _reader; }

  private:
    InputFile(Context& context,
              std::unique_ptr<std::istream> stream,
              std::optional<std::uintmax_t> size) noexcept;
    InputFile(Context& context, core::platform::NativeHandle handle) noexcept;

    platform::ProcessManager* _processes;
    std::unique_ptr<std::istream> _stream;
    core::platform::NativeHandle _handle = core::platform::InvalidHandle; ///< Instead of a stream.
    LineReader _reader;
};

} // namespace endo::commands
