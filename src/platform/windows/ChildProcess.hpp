// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file ChildProcess.hpp
/// @brief What starting a process on Windows takes, for spawn and captureOutput.

#if defined(_WIN32)
    #include <core/platform/Types.hpp>

    #include <algorithm>
    #include <array>
    #include <cstddef>
    #include <memory>
    #include <optional>
    #include <span>
    #include <string>
    #include <string_view>
    #include <vector>

    #include <windows.h>

namespace endo::platform
{

/// Closes a kernel handle, for a smart pointer.
struct HandleCloser
{
    /// @param handle What to close.
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};

/// A process-thread attribute list holding one attribute, deleted when it goes.
class AttributeList
{
  public:
    AttributeList()
    {
        auto size = SIZE_T { 0 };
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        _storage.resize(size);
        _initialized = InitializeProcThreadAttributeList(get(), 1, 0, &size) != 0;
    }

    ~AttributeList()
    {
        if (_initialized)
            DeleteProcThreadAttributeList(get());
    }

    AttributeList(AttributeList const&) = delete;
    AttributeList& operator=(AttributeList const&) = delete;
    AttributeList(AttributeList&&) = delete;
    AttributeList& operator=(AttributeList&&) = delete;

    /// Names the handles that the child inherits, and no others.
    /// @param handles Inheritable ones, none of them twice; must outlive this object.
    /// @return Whether the system took them.
    [[nodiscard]] bool setHandles(std::span<HANDLE> handles) noexcept
    {
        return _initialized
               && UpdateProcThreadAttribute(get(),
                                            0,
                                            PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                            static_cast<void*>(handles.data()),
                                            handles.size_bytes(),
                                            nullptr,
                                            nullptr)
                      != 0;
    }

    /// @return The list, for STARTUPINFOEXW.
    [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST get() noexcept
    {
        // An opaque type the API sizes and fills in; the storage is only its bytes.
        return reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(_storage.data());
    }

  private:
    std::vector<std::byte> _storage;
    bool _initialized = false;
};

/// The handles that one child inherits.
class ChildHandles
{
  public:
    /// Lets the child have a handle, whether or not it is inheritable.
    /// @param handle The handle.
    /// @return What it is called in the child: a copy that this object closes, or @p handle itself if there
    /// is
    ///         nothing to copy, as for a standard handle that is not there.
    [[nodiscard]] HANDLE addCopy(HANDLE handle)
    {
        auto* copy = HANDLE { nullptr };
        if (handle == nullptr || handle == core::platform::InvalidHandle
            || DuplicateHandle(
                   GetCurrentProcess(), handle, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS)
                   == 0)
            return handle;
        _copies.emplace_back(copy);
        _all.push_back(copy);
        return copy;
    }

    /// Lets the child have a handle under the same number, if it is inheritable.
    /// @param handle The handle.
    void add(HANDLE handle)
    {
        auto flags = DWORD { 0 };
        if (GetHandleInformation(handle, &flags) != 0 && (flags & HANDLE_FLAG_INHERIT) != 0
            && !std::ranges::contains(_all, handle))
            _all.push_back(handle);
    }

    /// @return All of them.
    [[nodiscard]] std::span<HANDLE> all() noexcept { return _all; }

  private:
    std::vector<std::unique_ptr<void, HandleCloser>> _copies;
    std::vector<HANDLE> _all;
};

/// @param text UTF-8, in which wrong bytes become U+FFFD.
/// @return It in UTF-16.
[[nodiscard]] inline std::wstring utf8ToWide(std::string_view text)
{
    if (text.empty())
        return {};
    auto const size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    auto result = std::wstring(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

/// @return The path of the system's own `cmd.exe`, whatever PATH and the working directory have.
[[nodiscard]] inline std::optional<std::wstring> commandProcessorPath()
{
    auto buffer = std::array<wchar_t, MAX_PATH + 1> {};
    auto const size = GetSystemDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (size == 0 || size >= buffer.size())
        return std::nullopt;
    return std::wstring { buffer.data(), size } + L"\\cmd.exe";
}

} // namespace endo::platform

#endif // _WIN32
