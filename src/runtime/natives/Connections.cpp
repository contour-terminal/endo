// SPDX-License-Identifier: Apache-2.0
#include <http/LocalTcpListener.hpp>

#include <core/async/SyncRun.hpp>
#include <core/net/BlockingSocket.hpp>
#include <core/net/HttpServer.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <thread>
#include <utility>

#include <runtime/natives/Connections.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// How long Ctrl-C can go unnoticed.
    constexpr auto BetweenQuestions = std::chrono::milliseconds { 50 };

    /// How long a client can take for its request, and for each part of the answer.
    constexpr auto Patience = std::chrono::seconds { 10 };

    /// How many clients can wait until they are accepted.
    constexpr auto MostWaiting = 1024;

    [[nodiscard]] core::platform::NativeHandle handleOf(http::SocketHandle socket) noexcept
    {
#if defined(_WIN32)
        return reinterpret_cast<core::platform::NativeHandle>(socket);
#else
        return socket;
#endif
    }

    /// A socket whose reads end when the program is stopped, or when the client takes too long.
    class ImpatientSocket final: public core::net::ISocket
    {
      public:
        /// @param socket Must outlive this object.
        /// @param stop Asked again and again; must outlive this object.
        ImpatientSocket(core::net::BlockingSocket& socket, StopQuestion const& stop):
            _socket { socket }, _stop { stop }
        {
            _socket.setReceiveDeadline(BetweenQuestions);
        }

        [[nodiscard]] core::net::IoAwaitable read(std::span<std::byte> buffer) override
        {
            while (true)
            {
                auto received = _socket.read(buffer).await_resume();
                auto const isLate = std::chrono::steady_clock::now() >= _end;
                if (received || !core::net::isDeadlineExpiry(received.error().code) || isLate || _stop())
                    return core::net::IoAwaitable { std::move(received) };
            }
        }

        [[nodiscard]] core::net::IoAwaitable write(std::span<std::byte const> buffer) override
        {
            return _socket.write(buffer);
        }

        void close() noexcept override { _socket.close(); }

        [[nodiscard]] bool isClosed() const noexcept override { return _socket.isClosed(); }

      private:
        core::net::BlockingSocket& _socket;
        StopQuestion const& _stop;
        std::chrono::steady_clock::time_point _end = std::chrono::steady_clock::now() + Patience;
    };

    /// @return What a map has at a number that a program has. It is always there.
    template <typename Value>
    [[nodiscard]] std::shared_ptr<Value> at(std::mutex& mutex,
                                            std::map<int64_t, std::shared_ptr<Value>> const& values,
                                            int64_t number)
    {
        auto const lock = std::scoped_lock { mutex };
        return values.at(number);
    }
} // namespace

struct NetConnections::Server
{
    http::LocalTcpListener listener;
    uint16_t port = 0;
};

struct NetConnections::Connection
{
    explicit Connection(core::platform::NativeHandle handle): socket { handle }
    {
        socket.setSendDeadline(Patience);
    }

    /// Waits for the request if it is not there yet.
    /// @return Nothing, or why there is none.
    [[nodiscard]] std::expected<void, std::string> receive(StopQuestion const& stop)
    {
        if (!request)
        {
            auto reader = ImpatientSocket { socket, stop };
            request =
                core::async::syncRun(core::net::readRequest(&reader)).transform_error([](auto const& error) {
                    return error.toString();
                });
        }
        return request->transform([](core::net::HttpRequest const&) {});
    }

    core::net::BlockingSocket socket;
    std::optional<std::expected<core::net::HttpRequest, std::string>>
        request; ///< Once somebody has asked for it.
};

NetConnections::NetConnections() = default;
NetConnections::~NetConnections() = default;

std::expected<int64_t, std::string> NetConnections::listen(uint16_t port)
{
    auto server = std::make_shared<Server>();
    auto const opened = server->listener.start(port, MostWaiting);
    if (!opened)
        return std::unexpected { opened.error() };
    server->port = *opened;
    auto const lock = std::scoped_lock { _mutex };
    _servers.emplace(++_last, std::move(server));
    return _last;
}

uint16_t NetConnections::port(int64_t server)
{
    return at(_mutex, _servers, server)->port;
}

std::optional<int64_t> NetConnections::next(int64_t server, StopQuestion const& stop)
{
    auto const known = at(_mutex, _servers, server);
    while (!stop())
    {
        auto const client = known->listener.waitForConnection(BetweenQuestions);
        // Such as too many open files. That passes once others are closed.
        if (!client)
            std::this_thread::sleep_for(BetweenQuestions);
        if (!client || !*client)
            continue;
        auto connection = std::make_shared<Connection>(handleOf(**client));
        auto const lock = std::scoped_lock { _mutex };
        _connections.emplace(++_last, std::move(connection));
        return _last;
    }
    return std::nullopt;
}

std::expected<std::string, std::string> NetConnections::path(int64_t connection, StopQuestion const& stop)
{
    auto const known = at(_mutex, _connections, connection);
    if (auto const received = known->receive(stop); !received)
        return std::unexpected { received.error() };
    return known->request->value().path;
}

std::expected<void, std::string> NetConnections::answer(int64_t connection,
                                                        std::string_view body,
                                                        StopQuestion const& stop)
{
    auto const known = at(_mutex, _connections, connection);
    // Whoever closes a connection with something to read left loses the answer on its way.
    if (auto const received = known->receive(stop); !received)
        return std::unexpected { received.error() };
    auto const written = core::async::syncRun(
        core::net::writeResponse(&known->socket, core::net::HttpResponse::ok(std::string { body })));
    if (!written)
        return std::unexpected { written.error().toString() };
    return {};
}

void NetConnections::closeServer(int64_t server)
{
    auto const lock = std::scoped_lock { _mutex };
    _servers.erase(server);
}

void NetConnections::close(int64_t connection)
{
    auto const lock = std::scoped_lock { _mutex };
    _connections.erase(connection);
}

std::size_t NetConnections::count()
{
    auto const lock = std::scoped_lock { _mutex };
    return _connections.size();
}

} // namespace endo::runtime::natives
