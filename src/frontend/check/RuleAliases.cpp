// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/RuleParts.hpp>

namespace endo::frontend
{

namespace
{
    /// @return The program that a command runs, if it is a single one with a plain name.
    [[nodiscard]] std::optional<std::string> programOf(syntax::CommandExpr const& command)
    {
        auto const* const stage =
            command.stages.size() == 1 ? std::get_if<syntax::ProgramStage>(&command.stages.front()) : nullptr;
        if (stage == nullptr || command.input != nullptr)
            return std::nullopt;
        auto const words = expandWord(stage->program);
        if (!words || words->words.size() != 1 || words->words.front().fragments.size() != 1)
            return std::nullopt;
        auto const* const name = std::get_if<std::string>(&words->words.front().fragments.front());
        return name == nullptr ? std::nullopt : std::optional { *name };
    }
} // namespace

void checkAliases(RuleInput const& input, Reports& reports)
{
    // A script keeps how a command ended, and looks at it. Only the prompt and its files have aliases.
    if (input.file.resolved.kind != typedtree::FileKind::Session)
        return;
    for (auto const& statement: input.file.resolved.file.statements)
    {
        auto const* const let = std::get_if<syntax::Let>(&statement->node);
        if (let == nullptr || let->kind != syntax::LetKind::Plain)
            continue;
        for (auto const& binding: let->bindings)
        {
            auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
            auto const* const command =
                binding.body == nullptr ? nullptr : std::get_if<syntax::CommandExpr>(&binding.body->node);
            if (name == nullptr || command == nullptr || !binding.parameters.empty()
                || programOf(*command) != name->name)
                continue;
            reports.warning(binding.target->range,
                            std::format("this runs '{0}' once, and '{0}' is then how that ended", name->name),
                            std::format("for an alias, write let {0} ...args = & {0} ...args, with your "
                                        "options in front of ...args",
                                        name->name));
        }
    }
}

} // namespace endo::frontend
