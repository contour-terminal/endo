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

    /// What the server and the coroutine beside it share.
    struct Serving
    {
        core::net::EventLoop& loop;
        StopQuestion const& stop;
        bool hasFailed = false; ///< Whether the handler wants the server to end.
    };

    /// Stops the loop once it is asked to, or the handler has failed. Takes a pointer, as a reference would
    /// look as if it lived as long as the coroutine.
    core::async::Task<void> watch(Serving const* serving)
    {
        while (!serving->hasFailed && !serving->stop())
            co_await serving->loop.delay(BetweenQuestions);
        // Leaves the last answer time to get out.
        if (serving->hasFailed)
            co_await serving->loop.delay(BetweenQuestions);
        serving->loop.requestStop();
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

    auto serving = Serving { .loop = loop, .stop = stop };
    loop.spawn(watch(&serving));
    auto const answer = [&](core::net::HttpRequest const& request) {
        auto body = serving.hasFailed ? std::nullopt : handler(request.path);
        if (body)
            return core::net::HttpResponse::ok(*std::move(body));
        serving.hasFailed = true;
        return core::net::HttpResponse::withStatus(500, "");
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
