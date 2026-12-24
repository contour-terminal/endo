// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <curl/curl.h>

/// @file CurlLibrary.hpp
/// libcurl, loaded only when something is fetched: it and what it needs take almost half of the time that
/// endo needs to start.

namespace endo::http
{

/// The functions of libcurl that HttpClient calls.
struct CurlLibrary
{
    decltype(&::curl_global_init) globalInit = nullptr;       ///< See curl_global_init().
    decltype(&::curl_global_cleanup) globalCleanup = nullptr; ///< See curl_global_cleanup().
    decltype(&::curl_easy_init) easyInit = nullptr;           ///< See curl_easy_init().
    decltype(&::curl_easy_cleanup) easyCleanup = nullptr;     ///< See curl_easy_cleanup().
    decltype(&::curl_easy_reset) easyReset = nullptr;         ///< See curl_easy_reset().
    decltype(&::curl_easy_setopt) easySetopt = nullptr;       ///< See curl_easy_setopt().
    decltype(&::curl_easy_getinfo) easyGetinfo = nullptr;     ///< See curl_easy_getinfo().
    decltype(&::curl_easy_perform) easyPerform = nullptr;     ///< See curl_easy_perform().
    decltype(&::curl_easy_strerror) easyStrerror = nullptr;   ///< See curl_easy_strerror().
    decltype(&::curl_slist_append) slistAppend = nullptr;     ///< See curl_slist_append().
    decltype(&::curl_slist_free_all) slistFreeAll = nullptr;  ///< See curl_slist_free_all().
};

/// Loads the library when it is called for the first time.
/// @return The functions; null if the library, or one of them, is not there.
[[nodiscard]] CurlLibrary const* curlLibrary();

} // namespace endo::http
