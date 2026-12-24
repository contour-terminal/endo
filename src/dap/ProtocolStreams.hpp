// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <array>
#include <expected>
#include <istream>
#include <memory>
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
    explicit HandleBuffer(core::platform::NativeHandle handle) noexcept: _handle { handle } {}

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
    std::array<char, 4096> _read {}; ///< What was read and not given out yet.
};

/// The standard input and output of this process, taken away from everybody else.
///
/// Whoever talks to a client over them cannot have others write there: not the program that is debugged, nor
/// a command that it starts, nor a message of some library. From take() on, standard output is standard error
/// for all others, and standard input is empty.
class ProtocolStreams
{
  public:
    /// Takes them. To be called once, before anything else reads or writes.
    /// @return Them; or why they cannot be taken.
    [[nodiscard]] static std::expected<std::unique_ptr<ProtocolStreams>, std::string> take();

    /// @param input What the client writes to; closed at the end, as the other one.
    /// @param output What the client reads.
    ProtocolStreams(core::platform::NativeHandle input, core::platform::NativeHandle output):
        _inputBuffer { input }, _outputBuffer { output }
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
