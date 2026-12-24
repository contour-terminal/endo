// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/platform/UserPaths.hpp>

#include <array>
#include <system_error>
#include <thread>

#include <windows.h>

#include <platform/SystemInformation.hpp>

namespace endo::platform
{

namespace
{
#if defined(_M_X64) || defined(_M_AMD64)
    constexpr auto Machine = "x86_64";
#elif defined(_M_ARM64)
    constexpr auto Machine = "aarch64";
#else
    constexpr auto Machine = "unknown";
#endif

    /// Windows does not tell where another user's files are. This looks beside the profile of the current
    /// one, in USERPROFILE and not in HOME, which can be anywhere.
    /// @param user The name of a user.
    /// @param environment Has USERPROFILE.
    /// @return The folder of that name, if there is one.
    [[nodiscard]] std::optional<std::string> otherHomeDirectory(std::string_view user,
                                                                core::Environment const& environment)
    {
        auto const profile = environment.get("USERPROFILE");
        if (!profile || profile->empty() || user.contains('\0'))
            return std::nullopt;
        auto const directory =
            core::pathFromTrustedUtf8(*profile).parent_path() / core::pathFromTrustedUtf8(user);
        auto ignored = std::error_code {};
        if (!std::filesystem::is_directory(directory, ignored))
            return std::nullopt;
        return core::pathToUtf8(directory);
    }

    class WindowsSystemInformation final: public SystemInformation
    {
      public:
        [[nodiscard]] std::optional<SystemNames> names() const override
        {
            return SystemNames {
                .system = "Windows", .node = hostName().value_or(""), .release = "10.0", .machine = Machine
            };
        }

        [[nodiscard]] std::optional<std::string> userName() const override
        {
            auto buffer = std::array<char, 256> {};
            auto size = static_cast<DWORD>(buffer.size());
            if (GetUserNameA(buffer.data(), &size) == 0)
                return std::nullopt;
            return std::string { buffer.data() };
        }

        [[nodiscard]] std::optional<std::string> homeDirectory(
            std::string_view user, core::Environment const& environment) const override
        {
            if (!user.empty())
                return otherHomeDirectory(user, environment);
            // HOME, else USERPROFILE: as all of endo finds the home directory.
            auto const directory = core::platform::homeDirectory(environment);
            if (!directory || directory->empty())
                return std::nullopt;
            return core::pathToUtf8(*directory);
        }

        [[nodiscard]] std::optional<std::string> hostName() const override
        {
            auto buffer = std::array<char, 256> {};
            auto size = static_cast<DWORD>(buffer.size());
            if (GetComputerNameA(buffer.data(), &size) == 0)
                return std::nullopt;
            return std::string { buffer.data() };
        }

        [[nodiscard]] core::platform::ProcessId ownProcess() const override { return GetCurrentProcessId(); }

        [[nodiscard]] unsigned processorCount() const override { return std::thread::hardware_concurrency(); }

        [[nodiscard]] std::filesystem::path temporaryDirectory(
            core::Environment const& environment) const override
        {
            // As GetTempPath(), but with these variables and not the global ones.
            for (auto const* const name: { "TMP", "TEMP", "USERPROFILE" })
                if (auto const directory = environment.get(name); directory && !directory->empty())
                    return core::pathFromTrustedUtf8(*directory);
            auto ignored = std::error_code {};
            return std::filesystem::temp_directory_path(ignored);
        }

        [[nodiscard]] std::chrono::system_clock::time_point now() const override
        {
            return std::chrono::system_clock::now();
        }

        [[nodiscard]] std::tm localTime(std::time_t time) const override
        {
            auto result = std::tm {};
            localtime_s(&result, &time);
            return result;
        }

        [[nodiscard]] std::tm utcTime(std::time_t time) const override
        {
            auto result = std::tm {};
            gmtime_s(&result, &time);
            return result;
        }
    };
} // namespace

SystemInformation const& nativeSystemInformation()
{
    static auto const instance = WindowsSystemInformation {};
    return instance;
}

} // namespace endo::platform
