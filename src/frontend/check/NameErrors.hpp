// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/Diagnostic.hpp>

namespace endo::frontend
{

/// Collects errors about names, and reports each one once for each name, at its first place, however often it
/// occurs.
class NameErrors
{
  public:
    /// Adds an error.
    /// @param range The place.
    /// @param name The name that it is about; of one with several parts the first.
    /// @param message What is wrong.
    /// @param makeHint Gives the hint; called for the first place only.
    template <std::invocable MakeHint>
    void add(SourceRange range, std::string_view name, std::string message, MakeHint const& makeHint)
    {
        if (_isMuted)
            return;
        auto const [position, isNew] =
            _errors.try_emplace(std::pair { std::string { name }, std::move(message) });
        ++position->second.count;
        if (!isNew)
            return;
        position->second.range = range;
        position->second.hint = makeHint();
    }

    /// Adds an error with a fixed hint.
    void add(SourceRange range, std::string_view name, std::string message, std::string_view hint = {})
    {
        add(range, name, std::move(message), [&] { return std::string { hint }; });
    }

    /// Drops all errors about a name, those already added too, since they follow from an error that has been
    /// reported.
    /// @param name The name; for a type `Port` also `tryPort` counts.
    void forgive(std::string_view name) { _forgiven.emplace(name); }

    /// Drops what follows, up to unmute().
    void mute() noexcept { _isMuted = true; }

    /// @return Whether mute() is in effect.
    [[nodiscard]] bool isMuted() const noexcept { return _isMuted; }

    /// Ends mute().
    void unmute() noexcept { _isMuted = false; }

    /// Reports all errors, and the errors and warnings in `others`, in the order of their places.
    void report(Diagnostics const& others, Diagnostics& diagnostics) const;

  private:
    /// An error that occurs at one or more places.
    struct Error
    {
        SourceRange range;     ///< The first place.
        std::string hint;      ///< What to write instead.
        std::size_t count = 0; ///< The number of places.
    };

    [[nodiscard]] bool isForgiven(std::string_view name) const;

    std::map<std::pair<std::string, std::string>, Error> _errors; ///< By name and message.
    std::set<std::string, std::less<>> _forgiven;
    bool _isMuted = false;
};

} // namespace endo::frontend
