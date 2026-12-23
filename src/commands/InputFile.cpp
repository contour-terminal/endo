// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>
#include <core/platform/PlatformError.hpp>

#include <filesystem>
#include <utility>

#include <fcntl.h>

#include <commands/InputFile.hpp>
#include <commands/Opening.hpp>

namespace endo::commands
{

InputFile::InputFile(Context& context,
                     std::unique_ptr<std::istream> stream,
                     std::optional<std::uintmax_t> size) noexcept:
    _processes { &context.processes }, _stream { std::move(stream) }, _reader { *_stream, context.stop, size }
{
}

InputFile::InputFile(Context& context, core::platform::NativeHandle handle) noexcept:
    _processes { &context.processes }, _handle { handle }, _reader { handle, context.stop }
{
}

InputFile::~InputFile()
{
    if (_handle != core::platform::InvalidHandle)
        _processes->closeHandle(_handle);
}

std::optional<std::string> InputFile::whyUnreadable(Context& context, std::string const& file)
{
    // A device is not known to the file system, see open().
    auto const path = core::platform::resolveDevicePath(file);
    if (path != std::filesystem::path(file))
        return std::nullopt;
    auto const isDirectory = context.files.isDirectory(path);
    auto const isPipeOrDevice =
        !isDirectory && !context.files.isRegularFile(path) && context.files.exists(path);
    if (isPipeOrDevice)
        return std::nullopt;
    // For a missing file and a directory, opening fails and says why. Any other is closed again at once.
    if (auto const opened = context.files.openRead(path); !opened)
        return opened.error();
    return isDirectory ? std::optional<std::string> { "Is a directory" } : std::nullopt;
}

std::expected<std::unique_ptr<InputFile>, std::string> InputFile::open(Context& context,
                                                                       std::string const& file,
                                                                       ReadExtent extent)
{
    // On Windows "/dev/null" becomes "NUL". Everything below asks about that path.
    auto const path = core::platform::resolveDevicePath(file);
    auto const& files = context.files;

    // The file system does not model devices, so it cannot be asked about a path that was rewritten. Any
    // other path must not be opened by handle if the file system does not have it: that would read the host's
    // disk.
    auto const isDevice = path != std::filesystem::path(file);
    auto const isPipeOrDevice =
        !files.isRegularFile(path) && !files.isDirectory(path) && (isDevice || files.exists(path));
    if (isPipeOrDevice)
    {
        auto const handle = openUnlessStopped(context.processes, path, O_RDONLY, context.stop);
        if (!handle)
        {
            // As when writing is stopped, so that runCommand() returns 130.
            context.written = platform::WriteResult::Stopped;
            return std::unexpected("interrupted");
        }
        if (!*handle)
            return std::unexpected(std::string { toString(handle->error()) });
        return std::unique_ptr<InputFile> { new InputFile { context, **handle } };
    }

    auto stream = files.openRead(path);
    if (!stream)
        return std::unexpected(stream.error());
    auto size = std::optional<std::uintmax_t> {};
    if (extent == ReadExtent::CurrentSize)
        if (auto const known = files.fileSize(path))
            size = *known;
    return std::unique_ptr<InputFile> { new InputFile { context, std::move(*stream), size } };
}

} // namespace endo::commands
