// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <system_error>
#include <utility>

#include <platform/LargeThread.hpp>

namespace endo::platform
{

#if defined(_WIN32)

LargeThread::LargeThread(std::function<void()> run): _thread { std::move(run) }
{
}

LargeThread::~LargeThread()
{
    _thread.join();
}

#else

namespace
{
    /// The usual limit for a main thread on Linux and macOS. Only what is used takes memory.
    constexpr auto StackSize = std::size_t { 8 } * 1024 * 1024;

    void check(int error, char const* what)
    {
        if (error != 0)
            throw std::system_error { error, std::generic_category(), what };
    }

    /// What pthread_create() calls.
    void* enter(void* run)
    {
        (*static_cast<std::function<void()>*>(run))();
        return nullptr;
    }
} // namespace

LargeThread::LargeThread(std::function<void()> run):
    _run { std::make_unique<std::function<void()>>(std::move(run)) }
{
    auto attributes = pthread_attr_t {};
    check(pthread_attr_init(&attributes), "pthread_attr_init");
    auto error = pthread_attr_setstacksize(&attributes, StackSize);
    if (error == 0)
        error = pthread_create(&_thread, &attributes, &enter, _run.get());
    pthread_attr_destroy(&attributes);
    check(error, "pthread_create");
}

LargeThread::~LargeThread()
{
    pthread_join(_thread, nullptr);
}

#endif

} // namespace endo::platform
