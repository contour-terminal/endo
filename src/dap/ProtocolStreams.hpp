// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <array>
#include <expected>
#include <istream>
#include <memory>
#include <optional>
#include <ostream>
#include <streambuf>
#include <string>

namespace endo::dap
{

/// Reads from a handle and writes to it, without a buffer for what is written.
class HandleBuffer final: public std::streambuf
{
  public:
    /// @param handle The handle; closed at the end.
    /// @param farewell Another one, which stays open: once it has something to read, nothing more is read
    ///                 from the first one. Not on Windows, where it is ignored.
    explicit HandleBuffer(core::platform::NativeHandle handle,
                          std::optional<core::platform::NativeHandle> farewell = std::nullopt) noexcept:
        _handle { handle }, _farewell { farewell }
    {
    }

    ~HandleBuffer() override;
    HandleBuffer(HandleBuffer const&) = delete;
    HandleBuffer(HandleBuffer&&) = delete;
    HandleBuffer& operator=(HandleBuffer const&) = delete;
    HandleBuffer& operator=(HandleBuffer&&) = delete;

  protected:
    int_type underflow() override;
    int_type overflow(int_type character) override;
    std::streamsize xsputn(char const* text, std::streamsize size) override;

  private:
    core::platform::NativeHandle _handle;
    std::optional<core::platform::NativeHandle> _farewell;
    std::array<char, 4096> _read {}; ///< What was read and not given out yet.
};

/// The standard input and output of this process, taken away from everybody else.
///
/// Whoever talks to a client over them cannot have others write there: not the program that is debugged, nor
/// a command that it starts, nor a message of some library. From take() on, standard output is standard error
/// for all others, and standard input is empty.
///
/// Editors end an adapter with a signal, some without another word. Except on Windows, SIGTERM, SIGHUP and
/// SIGINT only end the input from take() on, so that whoever reads it can still end the program that is
/// debugged and its commands. A second signal of the same kind ends the process.
class ProtocolStreams
{
  public:
    /// Takes them. To be called once, before anything else reads or writes.
    /// @return Them; or why they cannot be taken.
    [[nodiscard]] static std::expected<std::unique_ptr<ProtocolStreams>, std::string> take();

    /// @param input What the client writes to; closed at the end, as the other one.
    /// @param output What the client reads.
    /// @param farewell See HandleBuffer; for the input.
    ProtocolStreams(core::platform::NativeHandle input,
                    core::platform::NativeHandle output,
                    std::optional<core::platform::NativeHandle> farewell = std::nullopt):
        _inputBuffer { input, farewell }, _outputBuffer { output }
    {
    }

    /// @return What the client writes.
    [[nodiscard]] std::istream& input() noexcept { return _input; }

    /// @return What the client reads.
    [[nodiscard]] std::ostream& output() noexcept { return _output; }

  private:
    HandleBuffer _inputBuffer;
    HandleBuffer _outputBuffer;
    std::istream _input { &_inputBuffer };
    std::ostream _output { &_outputBuffer };
};

} // namespace endo::dap
