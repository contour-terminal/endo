// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/CommandWords.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/syntax/ShellText.hpp>

namespace endo::frontend
{

namespace
{
    /// The built-in commands whose words are any text, so that one with a `-` in front is nothing special.
    constexpr auto TextCommands = std::to_array<std::string_view>({ "echo" });

    /// @return Whether a text can be an option of a command. A `-` alone is a name for the standard input.
    [[nodiscard]] bool looksLikeOption(std::string_view text) noexcept
    {
        return text.size() > 1 && text.starts_with('-');
    }

    /// @return A text as a word of a command that is written out, in quotes where it needs them.
    [[nodiscard]] std::string wordFor(std::string_view text)
    {
        constexpr auto Plain = std::string_view { "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                                  "0123456789-_=./:" };
        return text.find_first_not_of(Plain) == std::string_view::npos ? std::string { text }
                                                                       : syntax::quotedText(text);
    }

    /// Finds computed arguments of built-in commands that are known to look like an option. They are data, so
    /// the command takes them for a name, which is hardly what the program means.
    class OptionValues: public RuleWalk
    {
      public:
        OptionValues(ResolvedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            if (let.kind != syntax::LetKind::Plain)
                return;
            for (auto const& binding: let.bindings)
            {
                auto const* const target = targetOf(binding.target->id);
                auto const isValue = std::holds_alternative<syntax::NamePattern>(binding.target->node)
                                     && binding.parameters.empty() && binding.body != nullptr;
                if (target == nullptr || !isValue)
                    continue;
                if (auto text = textOf(*binding.body))
                    _known.insert_or_assign(*target,
                                            Known { .name = binding.target->id, .text = std::move(*text) });
            }
        }

        /// Functions at the top level number their names from 0 again, so a name can replace another one.
        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            auto const* const target = targetOf(pattern.id);
            auto const known = target == nullptr ? _known.end() : _known.find(*target);
            if (known != _known.end() && known->second.name != pattern.id)
                _known.erase(known);
        }

        void found(syntax::Expr const& /*expr*/, syntax::CommandExpr const& node)
        {
            for (auto const& stage: node.stages)
                if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
                    if (auto const* const command = builtinCommandOf(*program);
                        command != nullptr && !std::ranges::contains(TextCommands, command->name))
                        checkArguments(*program, *command);
        }

      private:
        /// A name whose value is known.
        struct Known
        {
            syntax::NodeId name {}; ///< The pattern that defines it.
            std::string text;       ///< Its value as a text.
        };

        void checkArguments(syntax::ProgramStage const& stage, BuiltinCommand const& command)
        {
            // Behind an option that could take a value, a word is that value.
            auto isBehindOption = false;
            // Behind its first operand, such as the time of `timeout`, stands a program with its own words.
            auto isAtProgram = false;
            auto const check = [&](SourceRange range, std::optional<std::string> const& text) {
                if (std::exchange(isBehindOption, false))
                    return;
                if (text && looksLikeOption(*text))
                    report(range, command.name, *text);
                isAtProgram = command.runsProgram;
            };
            for (auto const& argument: stage.arguments)
            {
                if (isAtProgram)
                    return;
                if (argument.kind == syntax::ArgumentKind::Value)
                {
                    check(argument.range, textOf(*argument.value));
                    continue;
                }
                isBehindOption = isBehindOption && argument.kind == syntax::ArgumentKind::Word;
                if (argument.kind != syntax::ArgumentKind::Word)
                    continue;
                // areWordsCorrect() reports what is wrong with a word.
                auto const expanded = expandWord(argument);
                if (!expanded)
                    return;
                for (auto const& word: expanded->words)
                {
                    if (isData(word))
                    {
                        check(argument.range, textOf(*expanded, word));
                        continue;
                    }
                    auto const* const written =
                        word.fragments.empty() ? nullptr : std::get_if<std::string>(&word.fragments.front());
                    // What stands behind it is a name for everybody.
                    if (written != nullptr && *written == "--" && word.fragments.size() == 1)
                        return;
                    auto const isOption = written != nullptr && looksLikeOption(*written);
                    isAtProgram = command.runsProgram && !isOption && !isBehindOption;
                    isBehindOption = isOption;
                }
            }
        }

        void report(SourceRange range, std::string_view command, std::string_view text)
        {
            auto const shown = syntax::shownCode(text);
            _reports.warning(
                range,
                std::format("'{}' is passed to '{}' as a name, not as an option", shown, command),
                std::format("write it as a word: {} {}; or pass a list: ...([{}])",
                            command,
                            wordFor(shown),
                            syntax::quotedText(shown)));
        }

        /// @return The value of an expression as a text, if that is known without running anything.
        [[nodiscard]] std::optional<std::string> textOf(syntax::Expr const& expr) const
        {
            auto const& value = valueOf(expr);
            if (auto const* const text = std::get_if<syntax::StringLit>(&value.node))
                return text->value;
            if (auto const* const number = std::get_if<syntax::NumberLit>(&value.node))
                return textOf(*number);
            if (!std::holds_alternative<syntax::Name>(value.node))
                return std::nullopt;
            auto const* const target = targetOf(value.id);
            auto const known = target == nullptr ? _known.end() : _known.find(*target);
            return known == _known.end() ? std::nullopt : std::optional { known->second.text };
        }

        /// @return A number as a text, if that is the same as what is written.
        [[nodiscard]] static std::optional<std::string> textOf(syntax::NumberLit const& number)
        {
            auto const digits = std::string_view { number.text }.substr(number.text.starts_with('-') ? 1 : 0);
            auto const isPlain = !number.unit && !digits.empty() && !digits.starts_with('0')
                                 && digits.find_first_not_of("0123456789") == std::string_view::npos;
            return isPlain ? std::optional { number.text } : std::nullopt;
        }

        /// @return An argument that a word becomes, if all of its parts are known.
        [[nodiscard]] std::optional<std::string> textOf(ExpandedWords const& words,
                                                        ExpandedWord const& word) const
        {
            auto result = std::string {};
            for (auto const& fragment: word.fragments)
            {
                if (auto const* const written = std::get_if<std::string>(&fragment))
                {
                    result += *written;
                    continue;
                }
                auto const* const hole =
                    std::get_if<syntax::Expr const*>(&words.computed[std::get<std::size_t>(fragment)]);
                auto const text = hole == nullptr ? std::nullopt : textOf(**hole);
                if (!text)
                    return std::nullopt;
                result += *text;
            }
            return result;
        }

        [[nodiscard]] Target const* targetOf(syntax::NodeId node) const
        {
            auto const target = _file.targets.find(node);
            return target == _file.targets.end() ? nullptr : &target->second;
        }

        ResolvedFile const& _file;
        Reports& _reports;
        std::map<Target, Known> _known; ///< The names so far whose values are known.
    };
} // namespace

void checkOptionValues(RuleInput const& input, Reports& reports)
{
    auto rule = OptionValues { input.file.resolved, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
