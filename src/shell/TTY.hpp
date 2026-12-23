// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <atomic>
#include <chrono>
#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "Error.hpp"

#if !defined(_WIN32)
    #include <sys/ioctl.h>

    #include <termios.h>
#endif

namespace endo
{

/// Terminal size in rows and columns, with optional pixel dimensions.
struct TerminalSize
{
    uint16_t rows = 0;   ///< Number of rows
    uint16_t cols = 0;   ///< Number of columns
    uint16_t xpixel = 0; ///< Terminal width in pixels (0 if unknown)
    uint16_t ypixel = 0; ///< Terminal height in pixels (0 if unknown)
};

/// Abstract interface for terminal operations.
///
/// This interface abstracts platform-specific terminal operations, enabling
/// testability and cross-platform support.
class TTY
{
  public:
    TTY() = default;
    virtual ~TTY() = default;

    TTY(TTY const&) = delete;
    TTY& operator=(TTY const&) = delete;

    TTY(TTY&&) = default;
    TTY& operator=(TTY&&) = default;

    /// Returns the native handle for input.
    [[nodiscard]] virtual core::platform::NativeHandle inputFd() const noexcept = 0;

    /// Returns the native handle for output.
    [[nodiscard]] virtual core::platform::NativeHandle outputFd() const noexcept = 0;

    /// Returns the native handle for errors, where writeToStderr() writes to.
    [[nodiscard]] virtual core::platform::NativeHandle errorFd() const noexcept = 0;

    /// Checks if this TTY is connected to a real terminal.
    [[nodiscard]] virtual bool isTerminal() const noexcept = 0;

    /// Gets the terminal size.
    ///
    /// @return Terminal size on success, or an error
    [[nodiscard]] virtual std::expected<TerminalSize, ShellError> getSize() const = 0;

    virtual void setRawMode() = 0;
    virtual void restoreMode() = 0;

    /// Enable or disable input echo (for silent mode in read -s)
    /// @param enabled true to enable echo, false to disable
    virtual void setEchoEnabled(bool enabled) = 0;

    /// Read a single character with optional timeout
    /// @param timeout Maximum time to wait (0 = block indefinitely)
    /// @return Character read, or std::nullopt on timeout/EOF/error
    [[nodiscard]] virtual std::optional<char> readCharWithTimeout(
        std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) = 0;

    virtual void writeToStdout(std::string_view str) const = 0;

    template <typename... Args>
    void writeToStdout(std::format_string<Args...> const& fmt, Args&&... args) const
    {
        writeToStdout(std::format(fmt, std::forward<Args>(args)...));
    }

    virtual void writeToStderr(std::string_view str) const = 0;

    template <typename... Args>
    void writeToStderr(std::format_string<Args...> const& fmt, Args&&... args) const
    {
        writeToStderr(std::format(fmt, std::forward<Args>(args)...));
    }

    /// Checks if stderr is connected to a terminal.
    [[nodiscard]] virtual bool isStderrTerminal() const noexcept = 0;

    virtual void writeToStdin(std::string_view str) const = 0;

    template <typename... Args>
    void writeToStdin(std::format_string<Args...> const& fmt, Args&&... args) const
    {
        writeToStdin(std::format(fmt, std::forward<Args>(args)...));
    }
};

#if defined(_WIN32)

/// Windows implementation of the TTY interface.
///
/// Uses Console API for terminal operations, with VT processing enabled for
/// escape sequence support. Defined in platform/WindowsTTY.cpp.
class WindowsTTY final: public TTY
{
  public:
    WindowsTTY();
    ~WindowsTTY() override;

    [[nodiscard]] static WindowsTTY& instance();

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override;
    [[nodiscard]] bool isTerminal() const noexcept override;
    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override;
    void setRawMode() override;
    void restoreMode() override;
    void setEchoEnabled(bool enabled) override;
    [[nodiscard]] std::optional<char> readCharWithTimeout(
        std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) override;
    void writeToStdout(std::string_view str) const override;
    void writeToStderr(std::string_view str) const override;
    [[nodiscard]] bool isStderrTerminal() const noexcept override;
    void writeToStdin(std::string_view str) const override;

  private:
    core::platform::NativeHandle _hStdin = core::platform::InvalidHandle;
    core::platform::NativeHandle _hStdout = core::platform::InvalidHandle;
    unsigned long _originalInputMode = 0;
    unsigned long _originalOutputMode = 0;
};

/// Windows test TTY implementation using pipes.
///
/// Unlike POSIX PTY which provides true terminal semantics, this implementation
/// uses anonymous pipes for I/O redirection. Tests will see isTerminal() = false,
/// which is acceptable for test isolation. Defined in platform/WindowsTestPTY.cpp.
class WindowsTestPTY final: public TTY
{
  public:
    WindowsTestPTY();
    ~WindowsTestPTY() override;

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override;
    [[nodiscard]] bool isTerminal() const noexcept override;
    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override;
    void setRawMode() override;
    void restoreMode() override;
    void setEchoEnabled(bool enabled) override;
    [[nodiscard]] std::optional<char> readCharWithTimeout(
        std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) override;
    void writeToStdout(std::string_view str) const override;
    void writeToStderr(std::string_view str) const override;
    [[nodiscard]] bool isStderrTerminal() const noexcept override;
    void writeToStdin(std::string_view str) const override;

    /// @brief Returns everything written to the TTY so far.
    ///
    /// Blocks until the capture thread has drained the pipe, so a caller that has just
    /// finished a command observes all of its output.
    ///
    /// @return A copy of the captured output. By value deliberately: the capture thread
    ///         keeps appending to the buffer, so a view into it would race with reallocation.
    [[nodiscard]] std::string output() const;

    /// Sets the terminal size for testing resize behavior.
    void setSize(uint16_t rows, uint16_t cols);

  private:
    void outputCaptureLoop();

    // Input pipe: writeInputHandle -> readInputHandle (simulates stdin)
    core::platform::NativeHandle _readInputHandle = core::platform::InvalidHandle;
    core::platform::NativeHandle _writeInputHandle = core::platform::InvalidHandle;

    // Output pipe: writeOutputHandle -> readOutputHandle (captures stdout)
    core::platform::NativeHandle _readOutputHandle = core::platform::InvalidHandle;
    core::platform::NativeHandle _writeOutputHandle = core::platform::InvalidHandle;

    // Output capture
    std::string _output;
    std::thread _captureThread;
    mutable std::mutex _outputMutex;
    std::atomic<bool> _closed = false;

    /// Set while the capture thread is between taking bytes out of the pipe and appending
    /// them to _output. During that window the pipe looks empty although the capture is
    /// incomplete, so output() must keep waiting rather than conclude it has everything.
    std::atomic<bool> _transferring = false;

    /// Cleared once the capture loop exits, so a wait cannot spin forever.
    std::atomic<bool> _readerRunning = true;

    // Terminal size (fixed for tests)
    TerminalSize _terminalSize { .rows = 25, .cols = 80 };
};

using TestPTY = WindowsTestPTY;

#else  // POSIX

void setRawMode(core::platform::NativeHandle fd);

/// Safely closes a file descriptor and sets it to InvalidHandle.
///
/// @param fd Pointer to the file descriptor to close
void safeClose(core::platform::NativeHandle* fd) noexcept;

class RealTTY final: public TTY
{
  public:
    RealTTY();
    ~RealTTY() override;

    [[nodiscard]] static RealTTY& instance();

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override;
    [[nodiscard]] bool isTerminal() const noexcept override;
    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override;
    void setRawMode() override;
    void restoreMode() override;
    void setEchoEnabled(bool enabled) override;
    [[nodiscard]] std::optional<char> readCharWithTimeout(
        std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) override;
    void writeToStdout(std::string_view str) const override;
    void writeToStderr(std::string_view str) const override;
    [[nodiscard]] bool isStderrTerminal() const noexcept override;
    void writeToStdin(std::string_view str) const override;

  private:
    termios _originalTermios {};
    bool _hasTTY = false; ///< Whether a real TTY is available
};

// This is a TTY implementation that can be used for testing.
// It uses a PTY to simulate a TTY.
// The output of the TTY is stored in a buffer that can be inspected.
class TestPTY final: public TTY
{
  public:
    TestPTY();
    ~TestPTY() override;

    [[nodiscard]] core::platform::NativeHandle inputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle outputFd() const noexcept override;
    [[nodiscard]] core::platform::NativeHandle errorFd() const noexcept override;
    [[nodiscard]] bool isTerminal() const noexcept override;
    [[nodiscard]] std::expected<TerminalSize, ShellError> getSize() const override;
    void setRawMode() override;
    void restoreMode() override;
    void setEchoEnabled(bool enabled) override;
    [[nodiscard]] std::optional<char> readCharWithTimeout(
        std::chrono::milliseconds timeout = std::chrono::milliseconds::zero()) override;
    void writeToStdout(std::string_view str) const override;
    void writeToStderr(std::string_view str) const override;
    [[nodiscard]] bool isStderrTerminal() const noexcept override;
    void writeToStdin(std::string_view str) const override;

    /// @brief Returns everything written to the TTY so far.
    ///
    /// Blocks until the reader thread has drained the PTY, so a caller that has just
    /// finished a command observes all of its output rather than whatever happened to be
    /// captured by then.
    ///
    /// @return A copy of the captured output. By value deliberately: the reader thread
    ///         keeps appending to the buffer, so a view into it would race with reallocation.
    [[nodiscard]] std::string output() const;

    /// Sets the terminal size for testing resize behavior.
    void setSize(uint16_t rows, uint16_t cols);

  private:
    void outputUpdateLoop();

    std::string _output;
    std::thread _updateThread;
    mutable std::mutex _outputMutex;

    /// Set while the reader is between taking bytes out of the PTY and appending them to
    /// _output. During that window the PTY looks empty although the capture is incomplete,
    /// so output() must keep waiting rather than conclude it has everything.
    std::atomic<bool> _transferring = false;

    /// Cleared once the reader loop exits, so a wait cannot spin forever on a thread that
    /// will never consume anything again.
    std::atomic<bool> _readerRunning = true;

    core::platform::NativeHandle _ptyMaster = core::platform::InvalidHandle;
    core::platform::NativeHandle _ptySlave = core::platform::InvalidHandle;
    termios _baseTermios {};
    struct winsize _windowSize;

    std::atomic<bool> _closed = false;
};
#endif // !_WIN32

} // namespace endo
