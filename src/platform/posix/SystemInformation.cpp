// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cerrno>
#include <thread>
#include <vector>

#include <sys/utsname.h>

#include <pwd.h>
#include <unistd.h>

#include <platform/SystemInformation.hpp>

namespace endo::platform
{

namespace
{
    class PosixSystemInformation final: public SystemInformation
    {
      public:
        [[nodiscard]] std::optional<SystemNames> names() const override
        {
            struct utsname names {};
            if (::uname(&names) != 0)
                return std::nullopt;
            return SystemNames { .system = names.sysname,
                                 .node = names.nodename,
                                 .release = names.release,
                                 .machine = names.machine };
        }

        [[nodiscard]] std::optional<std::string> userName() const override
        {
            constexpr auto SizeLimit = std::size_t { 1 } << 20;
            auto buffer = std::vector<char>(1024);
            while (true)
            {
                struct passwd entry {};
                struct passwd* found = nullptr;
                auto const error = ::getpwuid_r(::geteuid(), &entry, buffer.data(), buffer.size(), &found);
                if (error == ERANGE && buffer.size() < SizeLimit)
                    buffer.resize(buffer.size() * 2);
                else if (error != EINTR)
                    return found != nullptr ? std::optional<std::string> { found->pw_name } : std::nullopt;
            }
        }

        [[nodiscard]] std::optional<std::string> hostName() const override
        {
            auto buffer = std::array<char, 256> {};
            // The last byte stays 0, also if the name is cut off.
            if (::gethostname(buffer.data(), buffer.size() - 1) != 0)
                return std::nullopt;
            return std::string { buffer.data() };
        }

        [[nodiscard]] core::platform::ProcessId ownProcess() const override { return ::getpid(); }

        [[nodiscard]] unsigned processorCount() const override { return std::thread::hardware_concurrency(); }

        [[nodiscard]] std::filesystem::path temporaryDirectory(
            core::Environment const& environment) const override
        {
            // As std::filesystem::temp_directory_path(), but with these variables and not the global ones.
            for (auto const* const name: { "TMPDIR", "TMP", "TEMP", "TEMPDIR" })
                if (auto const directory = environment.get(name); directory && !directory->empty())
                    return *directory;
            return "/tmp";
        }

        [[nodiscard]] std::chrono::system_clock::time_point now() const override
        {
            return std::chrono::system_clock::now();
        }

        [[nodiscard]] std::tm localTime(std::time_t time) const override
        {
            auto result = std::tm {};
            ::localtime_r(&time, &result);
            return result;
        }

        [[nodiscard]] std::tm utcTime(std::time_t time) const override
        {
            auto result = std::tm {};
            ::gmtime_r(&time, &result);
            return result;
        }
    };
} // namespace

SystemInformation const& nativeSystemInformation()
{
    static auto const instance = PosixSystemInformation {};
    return instance;
}

} // namespace endo::platform
