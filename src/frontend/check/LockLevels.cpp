// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <variant>

#include <frontend/check/LockLevels.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/Parentheses.hpp>
#include <typedtree/Effects.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto Takers = std::to_array<std::string_view>({ "Lock.change", "Lock.read" });

    /// Knows the locks of the top level and finds their uses. A name is defined in front of its uses.
    class LevelFinder: public RuleWalk
    {
      public:
        explicit LevelFinder(ResolvedFile const& file): _file { file } {}

        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            if (let.kind != syntax::LetKind::Plain)
                return;
            for (auto const& binding: let.bindings)
                if (auto const* const name = targetOf<TopLevelRef>(binding.target->id);
                    name != nullptr && binding.parameters.empty())
                    if (auto const level = levelOf(*binding.body))
                        _levels.emplace(name->binding, *level);
        }

        void found(syntax::Expr const& /*expr*/, syntax::Call const& call)
        {
            auto const& callee = syntax::withoutParentheses(*call.callee);
            auto const* const function = targetOf<BuiltinRef>(callee.id);
            auto const* const lock =
                targetOf<TopLevelRef>(syntax::withoutParentheses(*call.arguments.front()).id);
            if (function == nullptr || lock == nullptr || !takesLock(function->name))
                return;
            if (auto const level = _levels.find(lock->binding); level != _levels.end())
                uses.emplace(callee.id, level->second);
        }

        std::unordered_map<syntax::NodeId, uint32_t> uses; ///< See lockLevelsIn().

      private:
        template <typename Kind>
        [[nodiscard]] Kind const* targetOf(syntax::NodeId node) const
        {
            auto const target = _file.targets.find(node);
            return target == _file.targets.end() ? nullptr : std::get_if<Kind>(&target->second);
        }

        /// @return The level of the lock that an expression makes, if it says so.
        [[nodiscard]] std::optional<uint32_t> levelOf(syntax::Expr const& expr) const
        {
            auto const* const call = std::get_if<syntax::Call>(&syntax::withoutParentheses(expr).node);
            auto const* const function =
                call == nullptr ? nullptr
                                : targetOf<BuiltinRef>(syntax::withoutParentheses(*call->callee).id);
            if (function == nullptr)
                return std::nullopt;
            if (function->name == "Lock.make")
                return 0;
            auto const* const number =
                std::get_if<syntax::NumberLit>(&syntax::withoutParentheses(*call->arguments.front()).node);
            if (function->name != "Lock.at" || number == nullptr)
                return std::nullopt;
            auto level = uint32_t { 0 };
            auto const& text = number->text;
            auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), level);
            auto const isLevel = error == std::errc {} && end == text.data() + text.size()
                                 && level <= typedtree::EffectSet::HighestLevel;
            return isLevel ? std::optional { level } : std::nullopt;
        }

        ResolvedFile const& _file;
        std::map<typedtree::BindingId, uint32_t> _levels; ///< Of the names so far.
    };
} // namespace

bool takesLock(std::string_view name) noexcept
{
    return std::ranges::contains(std::span { Takers }, name);
}

std::unordered_map<syntax::NodeId, uint32_t> lockLevelsIn(ResolvedFile const& file)
{
    auto finder = LevelFinder { file };
    finder.visitAll(file.file);
    return std::move(finder.uses);
}

} // namespace endo::frontend
