// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <typedtree/Tree.hpp>

/// @file LendingPaths.hpp
/// What is known on the way through a function about the values that have one owner.
namespace endo::frontend
{

/// What a place starts with: a local name, or one at the top level of the file.
using LentName = std::variant<typedtree::LocalId, typedtree::BindingId>;

/// A name, or a part of what it holds: `c`, `c.pending`, `rows[i]`.
struct LentPlace
{
    /// An element in a path. Two elements of one list may be the same one, so no index is kept.
    static constexpr auto Element = "[]";

    LentName name;                  ///< The name.
    std::vector<std::string> parts; ///< The way from it: names of fields, and Element.

    auto operator<=>(LentPlace const&) const = default;

    /// @return Whether one of two places can be the other one, or a part of it.
    [[nodiscard]] bool overlaps(LentPlace const& other) const;

    /// @return Whether a place is this one or a part of it.
    [[nodiscard]] bool contains(LentPlace const& other) const;
};

/// For what something is lent.
enum class LentFor : uint8_t
{
    Looking,  ///< Others can look at it too.
    Changing, ///< Nobody else can use it.
};

/// Why something cannot be used.
struct LendingConflict
{
    /// The reasons.
    enum class Kind : uint8_t
    {
        Gone,         ///< It was handed over, or a part of it.
        LentToLook,   ///< It is to be changed or handed over, but somebody is looking at it.
        LentToChange, ///< Somebody is changing it.
    };

    Kind kind {};
    LentPlace place;        ///< What was handed over or lent.
    SourceRange earlier {}; ///< Where that was.

    bool operator==(LendingConflict const&) const = default;
};

/// The state at one place of a program: what is gone, and what is lent right now.
///
/// It only changes for the names that it is asked about, so a program that lends and hands over nothing keeps
/// an empty one.
class LendingPaths
{
  public:
    using Conflict = std::optional<LendingConflict>;

    /// @return Why a place cannot be looked at here.
    [[nodiscard]] Conflict look(LentPlace const& place) const;

    /// Lends a place until end().
    /// @return Why that is not possible; then nothing is lent.
    [[nodiscard]] Conflict lend(LentPlace const& place, LentFor use, SourceRange const& range);

    /// Hands over what is at a place.
    /// @return Why that is not possible; then nothing has changed.
    [[nodiscard]] Conflict take(LentPlace const& place, SourceRange const& range);

    /// Puts a new value into a place, so that it is there again.
    /// @return Why that is not possible; then nothing has changed.
    [[nodiscard]] Conflict put(LentPlace const& place);

    /// Forgets a name whose block ends.
    void forget(LentName const& name);

    /// @return How much is lent. For end().
    [[nodiscard]] std::size_t loans() const noexcept { return _loans.size(); }

    /// Ends all loans behind the first ones.
    /// @param count What loans() was in front of them.
    void end(std::size_t count)
    {
        _loans.erase(_loans.begin() + static_cast<std::ptrdiff_t>(count), _loans.end());
    }

    /// The program does not get here, as behind a `break`.
    void leave();

    [[nodiscard]] bool isReachable() const noexcept { return _isReachable; }

    /// Adds another way that leads to the same place. What is gone on one of them is gone.
    /// The loans stay: they end where the call ends that has them.
    /// @param other The state at its end.
    /// @return Whether that changed something.
    bool join(LendingPaths const& other);

    /// @return What is gone, and where it was handed over.
    [[nodiscard]] std::map<LentPlace, SourceRange> const& gone() const noexcept { return _gone; }

  private:
    struct Loan
    {
        LentPlace place;
        LentFor use {};
        SourceRange range {};
        bool operator==(Loan const&) const = default;
    };

    [[nodiscard]] Conflict findGone(LentPlace const& place) const;
    [[nodiscard]] Conflict findLoan(LentPlace const& place, LentFor use) const;

    std::map<LentPlace, SourceRange> _gone;
    std::vector<Loan> _loans; ///< The ones that began first stand first, and end last.
    bool _isReachable = true;
};

} // namespace endo::frontend
