// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/Diagnostic.hpp>

namespace endo::frontend
{

/// Collects errors about names, and reports each one once, at its first place, however often it occurs.
class NameErrors
{
  public:
    /// Adds an error.
    /// @param range The place.
    /// @param message What is wrong.
    /// @param makeHint Gives the hint; called for the first place only.
    template <std::invocable MakeHint>
    void add(SourceRange range, std::string message, MakeHint const& makeHint)
    {
        if (_isMuted)
            return;
        auto const [position, isNew] = _errors.try_emplace(std::move(message));
        ++position->second.count;
        if (!isNew)
            return;
        position->second.range = range;
        position->second.hint = makeHint();
    }

    /// Adds an error with a fixed hint.
    void add(SourceRange range, std::string message, std::string_view hint = {})
    {
        add(range, std::move(message), [&] { return std::string { hint }; });
    }

    /// @return Whether it is worth the time to look for similar names. After many errors it is not.
    [[nodiscard]] bool shouldSuggest() const noexcept { return _errors.size() <= MaxSuggestions; }

    /// Drops what follows, up to unmute().
    void mute() noexcept { _isMuted = true; }

    /// Ends mute().
    void unmute() noexcept { _isMuted = false; }

    /// Reports all errors, those in `others` too, in the order of their places.
    void report(Diagnostics const& others, Diagnostics& diagnostics) const;

  private:
    /// So many different errors get a hint with a similar name.
    static constexpr auto MaxSuggestions = std::size_t { 50 };

    /// An error that occurs at one or more places.
    struct Error
    {
        SourceRange range;     ///< The first place.
        std::string hint;      ///< What to write instead.
        std::size_t count = 0; ///< The number of places.
    };

    std::map<std::string, Error, std::less<>> _errors; ///< By their messages.
    bool _isMuted = false;
};

} // namespace endo::frontend
