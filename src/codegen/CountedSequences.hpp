// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file CountedSequences.hpp
/// Sequences with counted values.
///
/// A `seq` is a function value without parameters, whose code makes a frame: an object for one traversal. Its
/// slots are the number of the code that goes on, where that goes on, the element it gave last, what the body
/// uses from outside, the descriptions of the type variables, and what the body needs again after a `yield`.
///
/// The code that goes on gets the frame and gives it back with the next element, or ends it and gives 0. It
/// is the body as it stands in the source, with its values in ordinary locals. A `yield` stores those that
/// are still needed in the frame and returns. The next call fetches them and passes by all that is in front
/// of that `yield`. In between, the frame owns what it holds, so it can end at any `yield`.

namespace endo::codegen
{

/// The code of a function that goes through a sequence, while it is written.
class SequenceCode
{
  public:
    /// @param lowering The function. Has to outlive this object.
    /// @param body The body of the `seq`.
    /// @param element How its elements look.
    SequenceCode(Lowering& lowering, typedtree::ExprId body, Representation const& element);

    /// @return Whether there is a `yield` of the sequence in an expression.
    [[nodiscard]] bool canPauseIn(typedtree::ExprId id) const { return _pauses.contains(id); }

    /// @return Whether nothing is left to do after an expression.
    [[nodiscard]] bool isLast(typedtree::ExprId id) const { return _last.contains(id); }

    /// @return How the elements look.
    [[nodiscard]] Representation const& element() const noexcept { return _element; }

    /// Writes code that is passed by while the function is on its way to where it goes on.
    /// @param write Writes the code, which leaves nothing on the stack.
    [[nodiscard]] Lowered whenRunning(std::function<Lowered()> const& write);

    /// Pushes whether the function runs, and is not on its way to where it goes on.
    void pushIsRunning();

    /// Pushes whether the function is on its way to a `yield` in an expression.
    void pushGoesOnIn(typedtree::ExprId id);

    /// Notes a local that the frame has to hold at each `yield` until forget() is called. What it owns has to
    /// be 0 whenever it holds nothing.
    /// @param local The local, which has to be used for nothing else.
    void remember(Local local, Representation const& representation);

    /// Forgets the locals that remember() noted last.
    /// @param count How many.
    void forget(std::size_t count);

    /// Gives an element and stops here until the next call. Only while the function runs.
    /// @param id The `yield` or `yieldAll`.
    /// @param value Holds the element, which the frame takes over; nothing if it has no value.
    void pause(typedtree::ExprId id, std::optional<Local> value);

    /// Writes the end of the way to where the function goes on.
    void goOn();

    /// Lets another traversal, which is on the stack, take the place of this one.
    void handOver();

    /// Writes the function.
    /// @param captures The locals that the body uses from outside.
    /// @param representations How those look.
    /// @param descriptions How many type variables there are.
    [[nodiscard]] Lowered write(std::span<typedtree::LocalId const> captures,
                                std::span<Representation const> representations,
                                std::size_t descriptions);

    /// @return How the slots of the frame look, once the function is written.
    [[nodiscard]] std::vector<Representation> slots() const;

  private:
    /// The numbers of the `yield`s in an expression: they follow each other.
    struct Pauses
    {
        uint32_t first = 0;
        uint32_t count = 0;
    };

    /// Who ends what a slot holds while the function runs.
    enum class Owner : uint8_t
    {
        Frame,    ///< The frame, as of what the body uses from outside.
        Function, ///< The function, which takes it out of the frame.
    };

    /// Something that the frame holds.
    struct Slot
    {
        Slot(Local where, Representation const& how, Owner who):
            local { where }, representation { how }, owner { who }
        {
        }

        Local local;                   ///< Where it is while the function runs.
        Representation representation; ///< How it looks.
        Owner owner;                   ///< Who ends it.
    };

    void findPauses(typedtree::ExprId id);
    void findLast(typedtree::ExprId id);
    std::size_t slotOf(Local local, Representation const& representation);
    void store(Local local, Representation const& representation);
    void fetchAll();
    void end();

    Lowering& _lowering;
    typedtree::ExprId _body;
    Representation _element;
    std::map<typedtree::ExprId, Pauses> _pauses; ///< Of each expression with a `yield`.
    uint32_t _pauseCount = 0;
    std::set<typedtree::ExprId> _last;                         ///< See isLast().
    std::vector<Slot> _slots;                                  ///< The slots behind the fixed ones.
    std::vector<std::pair<Local, Representation>> _remembered; ///< See remember().
    std::optional<Local> _goesOnAt; ///< The number of the `yield` to go on at; 0 while the function runs.
};

/// What a loop needs from one round to the next. In a loop with a `yield`, the frame holds it as well.
class LoopState
{
  public:
    /// @param lowering The function under construction.
    /// @param loop The loop.
    LoopState(Lowering& lowering, typedtree::ExprId loop);
    ~LoopState();
    LoopState(LoopState const&) = delete;
    LoopState(LoopState&&) = delete;
    LoopState& operator=(LoopState const&) = delete;
    LoopState& operator=(LoopState&&) = delete;

    /// @return A local for a value that looks like this. What it owns has to be 0 whenever it holds nothing.
    [[nodiscard]] Local add(Representation const& representation);

  private:
    Lowering& _lowering;
    SequenceCode* _sequence; ///< Null if the loop has no `yield`.
    std::size_t _count = 0;
    std::vector<Temporary> _temporaries;
};

/// Writes code that a sequence passes by when it goes on somewhere in an expression.
/// @param id The expression.
/// @param write Writes the code, which leaves nothing on the stack.
[[nodiscard]] Lowered unlessGoingOn(Lowering& lowering,
                                    typedtree::ExprId id,
                                    std::function<Lowered()> const& write);

/// @return The sequence whose body is written, if it can stop somewhere in an expression; null if not.
[[nodiscard]] SequenceCode* pausingIn(Lowering& lowering, typedtree::ExprId id);

/// Writes the function that goes through a sequence, and pushes a new frame for it, in the function that
/// starts a traversal. The frame takes over the values of the captures.
/// @param start The function that starts it, in which the captures are bound.
/// @param captures The locals that the body uses from outside.
/// @param body The body of the `seq`.
/// @param element The type of its elements.
[[nodiscard]] Lowered pushCountedFrame(Lowering& start,
                                       std::span<typedtree::LocalId const> captures,
                                       typedtree::ExprId body,
                                       typedtree::TypeId element);

/// Replaces the sequence on the stack, which ends here, with the frame of a new traversal.
void startSequence(Lowering& lowering);

/// Goes on to the next element.
/// @param frame Holds the frame, and then the one with the element, or 0 if there is none.
void advanceSequence(Lowering& lowering, Local frame);

/// Pushes the element of a frame, which does not hold it any longer.
/// @param frame Holds the frame.
/// @param element How the element looks.
void takeElement(Lowering& lowering, Local frame, Representation const& element);

} // namespace endo::codegen
