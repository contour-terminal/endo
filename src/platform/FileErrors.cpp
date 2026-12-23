// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <system_error>

#include <platform/FileErrors.hpp>

#if defined(_WIN32)
    #include <windows.h>
#else
    #include <cerrno>
#endif

namespace endo::platform
{

bool isOtherFileSystem(std::string_view reason)
{
#if defined(_WIN32)
    constexpr auto SystemCode = static_cast<int>(ERROR_NOT_SAME_DEVICE);
#else
    constexpr auto SystemCode = EXDEV;
#endif
    // Windows has a text for the code of the system and another one for the portable code.
    auto const errors = std::array { std::error_code { SystemCode, std::system_category() },
                                     std::make_error_code(std::errc::cross_device_link) };
    return std::ranges::any_of(
        errors, [reason](std::error_code const& error) { return reason.contains(error.message()); });
}

} // namespace endo::platform
