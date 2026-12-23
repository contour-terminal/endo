// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <runtime/natives/Clock.hpp>

namespace endo::runtime::natives
{

/// Answers a request.
/// Gets the path that was requested, and returns the body of the answer. Nothing if it failed: then the
/// answer has the status 500, and the server ends.
using RequestHandler = std::function<std::optional<std::string>(std::string_view path)>;

/// Serves HTTP on this computer.
class RequestServer
{
  public:
    RequestServer() = default;
    RequestServer(RequestServer const&) = delete;
    RequestServer(RequestServer&&) = delete;
    RequestServer& operator=(RequestServer const&) = delete;
    RequestServer& operator=(RequestServer&&) = delete;
    virtual ~RequestServer() = default;

    /// Serves at 127.0.0.1 until it is stopped.
    /// @param port The port.
    /// @param handler Answers the requests, one at a time and on the thread that called this. Must not throw.
    /// @param stop Is asked again and again.
    /// @return Nothing once it was stopped, or why the port cannot be opened.
    [[nodiscard]] virtual std::expected<void, std::string> serve(uint16_t port,
                                                                 RequestHandler const& handler,
                                                                 StopQuestion const& stop) = 0;
};

/// The real one.
class NetRequestServer final: public RequestServer
{
  public:
    [[nodiscard]] std::expected<void, std::string> serve(uint16_t port,
                                                         RequestHandler const& handler,
                                                         StopQuestion const& stop) override;
};

} // namespace endo::runtime::natives
