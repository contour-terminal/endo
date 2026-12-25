// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include <runtime/natives/Clock.hpp>

namespace endo::runtime::natives
{

/// Ports that take HTTP requests, and the connections to them. All threads of a program share one object. The
/// type system makes sure that only one thread uses a number, and that nobody uses it any more once it is
/// closed.
class Connections
{
  public:
    Connections() = default;
    Connections(Connections const&) = delete;
    Connections(Connections&&) = delete;
    Connections& operator=(Connections const&) = delete;
    Connections& operator=(Connections&&) = delete;
    virtual ~Connections() = default;

    /// Opens a port at 127.0.0.1.
    /// @param port The port; 0 for one that is free.
    /// @return The number of the server, or why there is none.
    [[nodiscard]] virtual std::expected<int64_t, std::string> listen(uint16_t port) = 0;

    /// @param server The number of a server.
    /// @return Its port.
    [[nodiscard]] virtual uint16_t port(int64_t server) = 0;

    /// Waits for a client.
    /// @param server The number of the server.
    /// @param stop Is asked again and again.
    /// @return The number of the connection; nothing if it was stopped.
    [[nodiscard]] virtual std::optional<int64_t> next(int64_t server, StopQuestion const& stop) = 0;

    /// Waits for the request of a client, which has some seconds to send it.
    /// @param connection The number of the connection.
    /// @param stop Is asked again and again.
    /// @return The path that it asks for, or why there is none.
    [[nodiscard]] virtual std::expected<std::string, std::string> path(int64_t connection,
                                                                       StopQuestion const& stop) = 0;

    /// Answers the request of a client.
    /// @param connection The number of the connection.
    /// @param body The body of the answer.
    /// @param stop Is asked again and again while the request is not there yet.
    /// @return Nothing, or why the client does not get it.
    [[nodiscard]] virtual std::expected<void, std::string> answer(int64_t connection,
                                                                  std::string_view body,
                                                                  StopQuestion const& stop) = 0;

    /// Closes a server.
    /// @param server Its number, which is not used any more.
    virtual void closeServer(int64_t server) = 0;

    /// Closes a connection.
    /// @param connection Its number, which is not used any more.
    virtual void close(int64_t connection) = 0;
};

/// The real ones.
class NetConnections final: public Connections
{
  public:
    NetConnections();
    NetConnections(NetConnections const&) = delete;
    NetConnections(NetConnections&&) = delete;
    NetConnections& operator=(NetConnections const&) = delete;
    NetConnections& operator=(NetConnections&&) = delete;
    ~NetConnections() override;

    [[nodiscard]] std::expected<int64_t, std::string> listen(uint16_t port) override;
    [[nodiscard]] uint16_t port(int64_t server) override;
    [[nodiscard]] std::optional<int64_t> next(int64_t server, StopQuestion const& stop) override;
    [[nodiscard]] std::expected<std::string, std::string> path(int64_t connection,
                                                               StopQuestion const& stop) override;
    [[nodiscard]] std::expected<void, std::string> answer(int64_t connection,
                                                          std::string_view body,
                                                          StopQuestion const& stop) override;
    void closeServer(int64_t server) override;
    void close(int64_t connection) override;

    /// @return How many connections are open.
    [[nodiscard]] std::size_t count();

  private:
    struct Server;
    struct Connection;

    std::mutex _mutex; ///< Guards the maps, but not what is in them.
    std::map<int64_t, std::shared_ptr<Server>> _servers;
    std::map<int64_t, std::shared_ptr<Connection>> _connections;
    int64_t _last = 0; ///< The last number that was given.
};

} // namespace endo::runtime::natives
