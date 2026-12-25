// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Inferrer.hpp>

/// What can fail: `?`, `?|`, `?.`, `try`, and values that must be closed.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;
}

void Inferrer::within(Exit exit, std::function<void()> const& body)
{
    _exits.push_back(exit);
    body();
    _exits.pop_back();
}

std::optional<TermId> Inferrer::wrappedType(syntax::Expr const& operand,
                                            TermId type,
                                            std::string_view sign,
                                            std::string hint)
{
    auto const kind = _unifier.kind(type);
    if (kind == TermKind::Option || kind == TermKind::Result)
        return type;
    if (kind == TermKind::Any)
        return std::nullopt;
    if (kind == TermKind::Variable && !_unifier.isNumber(type))
    {
        _errors.report(valueOf(operand).range,
                       "the type of this is not known",
                       "add a type annotation, as in (x: option<i64>)");
        return std::nullopt;
    }
    auto write = TermWriter { _unifier };
    _errors.report(valueOf(operand).range,
                   std::format("'{}' needs an option or a result, got {}", sign, write(type)),
                   std::move(hint));
    return std::nullopt;
}

// {{{ `?`

void Inferrer::propagate(syntax::Expr const& expr, syntax::Unary const& node, TermId expected)
{
    auto const type = inferPlain(*node.operand);
    auto const exit = _exits.back();
    if (exit.kind == ExitKind::Nothing || exit.kind == ExitKind::Cleanup)
    {
        _errors.report(expr.range, std::format("'?' cannot be used in {}", exit.name), "use 'match'");
        giveUp(expr, expected);
        return;
    }

    // As the result of a function, the value must be wrapped again.
    auto const isResult =
        exit.kind == ExitKind::Function && _unifier.resolve(expected) == _unifier.resolve(exit.type);
    auto const reportNotWrapped = [&](std::string_view example) {
        _errors.report(expr.range,
                       "'?' takes the value out, but the function must give an option or a result",
                       std::format("write Ok or Some around it, as in {}", example));
        giveUp(expr, expected);
    };
    if (isResult && _unifier.kind(type) == TermKind::Variable && !_unifier.isNumber(type))
    {
        reportNotWrapped("Ok (x?)");
        return;
    }
    // What the function gives can tell what the operand is.
    auto const target = _aliases.plain(exit.type);
    if (_unifier.kind(type) == TermKind::Variable && _unifier.kind(target) == TermKind::Option)
        expect(type, _unifier.make(TermKind::Option, { fresh() }));
    if (_unifier.kind(type) == TermKind::Variable && _unifier.kind(target) == TermKind::Result)
        expect(type, _unifier.make(TermKind::Result, { fresh(), _unifier.part(target, 1) }));
    auto const wrapped = wrappedType(*node.operand, type, "?");
    if (!wrapped || !leaveWith(expr, *wrapped, exit, { .what = "'?'", .hint = "use 'match'", .result = {} }))
    {
        _exits.back().use = ExitUse::Reported;
        giveUp(expr, expected);
        return;
    }
    auto const value = _unifier.part(*wrapped, 0);
    if (isResult && !_aliases.fit(expected, value))
    {
        reportNotWrapped(_unifier.kind(*wrapped) == TermKind::Option ? "Some (x?)" : "Ok (x?)");
        return;
    }
    give(expr, expected, value);
}

bool Inferrer::reportEnd(syntax::Expr const& expr, TermId expected, TermId actual)
{
    auto& exit = _exits.back();
    if (exit.kind != ExitKind::Function || exit.use == ExitUse::Unused
        || _unifier.resolve(expected) != _unifier.resolve(exit.type))
        return false;
    if (exit.use == ExitUse::Reported)
        return true;
    auto const type = _aliases.plain(expected);
    auto const isOption = _unifier.kind(type) == TermKind::Option;
    if (!isOption && _unifier.kind(type) != TermKind::Result)
        return false;
    auto const wrapper = isOption ? std::string_view { "Some" } : std::string_view { "Ok" };
    auto const actualKind = _unifier.kind(_aliases.plain(actual));
    auto hint = std::string {};
    if (_unifier.is(actual, Primitive::Unit))
        hint = std::format("write {} () behind it, on a line of its own", wrapper);
    else if (actualKind != TermKind::Option && actualKind != TermKind::Result)
        hint = std::format("end with {} (…){}",
                           wrapper,
                           isOption ? ", or write ?| and another value in place of the '?'" : "");
    auto write = TermWriter { _unifier };
    _errors.report(
        valueOf(expr).range, write.format("expected {}, got {}", expected, actual), std::move(hint));
    exit.use = ExitUse::Reported;
    return true;
}

bool Inferrer::canGiveResult() const
{
    auto const& exit = _exits.back();
    return exit.kind == ExitKind::Function && exit.choice == ResultChoice::Free
           && _unifier.kind(_aliases.plain(exit.type)) != TermKind::Result;
}

bool Inferrer::leaveWith(syntax::Expr const& expr, TermId wrapped, Exit const& exit, Leaving const& leaving)
{
    if (exit.kind == ExitKind::File)
        return true;
    auto& use = _exits.back().use;
    use = use == ExitUse::Reported ? use : ExitUse::Used;
    auto const isOption = _unifier.kind(wrapped) == TermKind::Option;
    auto const needed = isOption ? _unifier.make(TermKind::Option, { fresh() })
                                 : _unifier.make(TermKind::Result, { fresh(), _unifier.part(wrapped, 1) });
    auto const target = _aliases.plain(exit.type);
    auto write = TermWriter { _unifier };
    if (target != _unifier.resolve(exit.type))
    {
        // The function promises more than an option or a result, and nothing would check it.
        use = ExitUse::Reported;
        _errors.report(
            expr.range,
            std::format("{} cannot give a value of the type '{}', its condition has to be checked",
                        leaving.what,
                        write(exit.type)),
            std::format("{}, with {} (…) around each result", leaving.hint, _unifier.nameOf(exit.type).name));
        return false;
    }
    if (_aliases.fit(target, needed))
        return true;
    use = ExitUse::Reported;
    auto const passed = isOption ? std::string { "None" }
                                 : std::format("an error of the type {}", write(_unifier.part(wrapped, 1)));
    _errors.report(expr.range,
                   std::format("{} passes {} on, but the {} {}",
                               leaving.what,
                               passed,
                               exit.kind == ExitKind::Try ? "'try' handles" : "function gives",
                               write(target)),
                   leaving.result.empty() || !canGiveResult()
                       ? std::string { leaving.hint }
                       : std::format("let the function give {}, or {}", leaving.result, leaving.hint));
    return false;
}

// }}}
// {{{ `?|` and `?.`

void Inferrer::addValue(syntax::Expr const& expr, TermId value, Branches& branches)
{
    if (!branches.isExpected)
    {
        addBranch(valueOf(expr).range, value, branches);
        return;
    }
    if (auto const isExpected = _aliases.fit(branches.type, value); !isExpected)
    {
        _errors.mismatch(valueOf(expr).range, branches.type, value, isExpected.error());
        _unifier.giveUp(value);
    }
}

std::string Inferrer::pipedDefaultHint(syntax::Expr const& expr, syntax::Binary const& node, TermId left)
{
    auto const piped = _pipedInto.find(expr.id);
    if (piped == _pipedInto.end() || _unifier.kind(left) != TermKind::Function)
        return {};
    auto const result = _unifier.kind(_unifier.part(left, 1));
    if (result != TermKind::Option && result != TermKind::Result)
        return {};
    return std::format(
        "write ({} |> {}) ?| {}", shortCode(*piped->second), shortCode(*node.left), shortCode(*node.right));
}

void Inferrer::defaultValue(syntax::Expr const& expr, syntax::Binary const& node, TermId expected)
{
    auto const left = inferPlain(*node.left);
    auto const wrapped = wrappedType(*node.left, left, "?|", pipedDefaultHint(expr, node, left));
    if (!wrapped)
    {
        _unifier.giveUp(left);
        std::ignore = infer(*node.right);
        giveUp(expr, expected);
        return;
    }
    auto branches = branchesOf(expected);
    addValue(*node.left, _unifier.part(*wrapped, 0), branches);
    checkBranch(*node.right, branches);
    finishBranches(expr, expected, branches);
}

void Inferrer::optionalField(syntax::Expr const& expr, syntax::Field const& node, TermId expected)
{
    auto const base = inferPlain(*node.base);
    auto const kind = _unifier.kind(base);
    auto member = std::optional<TermId> {};
    if (kind == TermKind::Option)
    {
        member = memberOf(expr, node, _unifier.part(base, 0));
    }
    else if (kind == TermKind::Variable || kind == TermKind::Any)
    {
        std::ignore = wrappedType(*node.base, base, "?.");
    }
    else
    {
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(*node.base).range, std::format("'?.' needs an option, got {}", write(base)));
    }
    if (!member)
    {
        giveUp(expr, expected);
        return;
    }
    // A field that is an option itself is not wrapped once more, so that `a?.b?.c` works.
    auto const type = _aliases.plain(*member);
    give(expr,
         expected,
         _unifier.kind(type) == TermKind::Option ? type : _unifier.make(TermKind::Option, { type }));
}

// }}}
// {{{ `try`

void Inferrer::visit(syntax::Expr const& expr, syntax::TryWith const& node, TermId expected)
{
    auto const errorsBefore = _errors.count();
    auto const handled = fresh();
    auto type = TermId {};
    within({ .kind = ExitKind::Try, .type = handled }, [&] { type = inferPlain(*node.body); });
    auto const value = valueOfTry(*node.body, type, handled, errorsBefore);

    // The body gives its value without the Ok around it. So if a function that must give a result ends here,
    // the whole 'try' is wrong, and not its body or arms.
    constexpr auto OkBehind = std::string_view { "write Ok () behind the whole 'try', on a line of its own" };
    auto const isResultMissing = [&](TermId given) {
        return _unifier.is(given, Primitive::Unit) && _unifier.kind(expected) == TermKind::Result;
    };
    auto branches = branchesOf(isResultMissing(value) ? fresh() : expected);
    branches.hintForResult = OkBehind;
    addValue(*node.body, value, branches);
    checkArms(node.arms, handled, branches);
    // An arm can be the first to tell that the function gives a result.
    if (!isResultMissing(branches.type))
    {
        finishBranches(expr, expected, branches);
        return;
    }
    auto write = TermWriter { _unifier };
    _errors.report(
        expr.range, std::format("expected {}, got unit", write(expected)), std::string { OkBehind });
    giveUp(expr, expected);
}

TermId Inferrer::valueOfTry(syntax::Expr const& body, TermId type, TermId handled, std::size_t errorsBefore)
{
    auto const kind = _unifier.kind(type);
    auto const giveUpAll = [&] {
        _unifier.giveUp(handled);
        _unifier.giveUp(type);
        return _unifier.any();
    };
    if (kind == TermKind::Option || kind == TermKind::Result)
    {
        if (_aliases.fit(handled, type))
            return _unifier.part(type, 0);
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(body).range,
                       write.format("the 'try' handles {}, but its body gives {}", handled, type));
        return giveUpAll();
    }
    // Whether the value is taken out of an option or result must not depend on what follows.
    if (kind == TermKind::Variable && !_unifier.isNumber(type))
        std::ignore = wrappedType(body, type, "try");
    if (_errors.count() > errorsBefore || kind == TermKind::Any)
        return giveUpAll();
    if (_unifier.kind(handled) == TermKind::Variable)
    {
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(body).range,
                       std::format("nothing in this 'try' can fail; its type is {}", write(type)),
                       "remove the 'try'");
        return giveUpAll();
    }
    // The type of `Ok` or `Some` in what is handled is open if only a `?` gives it.
    if (_unifier.kind(_unifier.part(handled, 0)) == TermKind::Variable)
        expect(_unifier.part(handled, 0), type);
    return type;
}

void Inferrer::visit(syntax::Expr const& /*expr*/, syntax::TryFinally const& node, TermId expected)
{
    check(*node.body, expected);
    within({ .kind = ExitKind::Cleanup, .name = "a 'finally' part" },
           [&] { check(*node.cleanup, primitive(Primitive::Unit)); });
}

// }}}
// {{{ Values that must be closed

bool Inferrer::isClosed(TypeName const& type) const
{
    if (type.module == BuiltinModule)
    {
        auto const* const known = _catalogue.findType(type.name);
        return known != nullptr && !known->closedBy.empty();
    }
    if (type.module.empty())
        return _closedTypes.contains(type.name);
    return std::ranges::any_of(reachableModules(_imported), [&](ModuleInterface const* module) {
        auto const known = module->types.find(type.name);
        return module->name == type.module && known != module->types.end() && known->second.kind.has_value();
    });
}

void Inferrer::checkClosable(syntax::Let const& let, syntax::Pattern const& pattern, TermId type)
{
    auto const isClosable = [&](TermId id) {
        auto const plain = _aliases.plain(id);
        return _unifier.kind(plain) == TermKind::Named && isClosed(_unifier.nameOf(plain));
    };
    auto const kind = _unifier.kind(type);
    if (kind == TermKind::Any || isClosable(type))
        return;
    if (kind == TermKind::Variable && !_unifier.isNumber(type))
    {
        _errors.report(
            pattern.range, "the type of this is not known", "add a type annotation, as in (h: FileHandle)");
        _unifier.giveUp(type);
        return;
    }
    auto const isWrapped = kind == TermKind::Option || kind == TermKind::Result;
    auto write = TermWriter { _unifier };
    _errors.report(pattern.range,
                   std::format("'let {}' is for a value that must be closed, and this is {}",
                               let.kind == syntax::LetKind::Use ? "use" : "manual",
                               write(type)),
                   isWrapped && isClosable(_unifier.part(type, 0)) ? "take the value out with '?'"
                                                                   : "write 'let'");
    _unifier.giveUp(type);
}

// }}}

} // namespace endo::frontend
