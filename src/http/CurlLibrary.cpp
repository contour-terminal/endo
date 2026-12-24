// SPDX-License-Identifier: Apache-2.0
#include "CurlLibrary.hpp"

#include <optional>

#ifdef ENDO_CURL_LIBRARY
    #include <dlfcn.h>
#endif

namespace endo::http
{

namespace
{
#ifdef ENDO_CURL_LIBRARY
    /// Finds a function in a library.
    /// @return Whether it is there.
    template <typename Function>
    [[nodiscard]] bool find(void* library, char const* name, Function& function)
    {
        function = reinterpret_cast<Function>(dlsym(library, name));
        return function != nullptr;
    }

    [[nodiscard]] std::optional<CurlLibrary> load()
    {
        // It is never closed: other code can have it open too, and it does not like to be loaded twice.
        auto* const library = dlopen(ENDO_CURL_LIBRARY, RTLD_NOW | RTLD_LOCAL);
        if (library == nullptr)
            return std::nullopt;
        auto curl = CurlLibrary {};
        auto const isWhole = find(library, "curl_global_init", curl.globalInit)
                             && find(library, "curl_global_cleanup", curl.globalCleanup)
                             && find(library, "curl_easy_init", curl.easyInit)
                             && find(library, "curl_easy_cleanup", curl.easyCleanup)
                             && find(library, "curl_easy_reset", curl.easyReset)
                             && find(library, "curl_easy_setopt", curl.easySetopt)
                             && find(library, "curl_easy_getinfo", curl.easyGetinfo)
                             && find(library, "curl_easy_perform", curl.easyPerform)
                             && find(library, "curl_easy_strerror", curl.easyStrerror)
                             && find(library, "curl_slist_append", curl.slistAppend)
                             && find(library, "curl_slist_free_all", curl.slistFreeAll);
        return isWhole ? std::optional { curl } : std::nullopt;
    }
#else
    [[nodiscard]] std::optional<CurlLibrary> load()
    {
        return CurlLibrary { .globalInit = &::curl_global_init,
                             .globalCleanup = &::curl_global_cleanup,
                             .easyInit = &::curl_easy_init,
                             .easyCleanup = &::curl_easy_cleanup,
                             .easyReset = &::curl_easy_reset,
                             .easySetopt = &::curl_easy_setopt,
                             .easyGetinfo = &::curl_easy_getinfo,
                             .easyPerform = &::curl_easy_perform,
                             .easyStrerror = &::curl_easy_strerror,
                             .slistAppend = &::curl_slist_append,
                             .slistFreeAll = &::curl_slist_free_all };
    }
#endif
} // namespace

CurlLibrary const* curlLibrary()
{
    static auto const library = load();
    return library ? &*library : nullptr;
}

} // namespace endo::http
