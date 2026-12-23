// SPDX-License-Identifier: Apache-2.0
#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/HttpServer.hpp>
#include <core/net/IoBackend.hpp>
#include <core/net/Sockets.hpp>

#include <chrono>
#include <utility>

#include <runtime/natives/RequestServer.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// How long Ctrl-C can go unnoticed.
    constexpr auto BetweenQuestions = std::chrono::milliseconds { 50 };

    /// Stops @p loop once @p stop says so. Takes pointers, as references would not live as long as the
    /// coroutine.
    core::async::Task<void> watch(core::net::EventLoop* loop, StopQuestion const* stop)
    {
        while (!(*stop)())
            co_await loop->delay(BetweenQuestions);
        loop->requestStop();
    }
} // namespace

std::expected<void, std::string> NetRequestServer::serve(uint16_t port,
                                                         RequestHandler const& handler,
                                                         StopQuestion const& stop)
{
    auto const backend = core::net::makeDefaultBackend();
    auto loop = core::net::EventLoop { *backend };
    auto listener = core::net::listen(loop, "127.0.0.1", port);
    if (!listener)
        return std::unexpected { listener.error().toString() };

    loop.spawn(watch(&loop, &stop));
    auto const answer = [&](core::net::HttpRequest const& request) {
        auto body = handler(request.path);
        if (!body)
            loop.requestStop();
        return core::net::HttpResponse::ok(std::move(body).value_or(""));
    };
    try
    {
        loop.blockOn(core::net::serve(&loop, listener->get(), answer));
    }
    catch (core::async::OperationCancelled const&)
    {
        // Stopped. Closed here, so that the port is free again at once.
        listener->get()->close();
    }
    return {};
}

} // namespace endo::runtime::natives
