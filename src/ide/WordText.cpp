// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <utility>
#include <variant>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <ide/WordText.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// Knows no names, so the first word of a line is a program.
    class NoNames final: public syntax::WordScope
    {
      public:
        [[nodiscard]] syntax::WordMeaning meaningOf(std::string_view /*name*/) const override { return {}; }
    };

    /// @return A text in single quotes, in which nothing is special.
    [[nodiscard]] std::string inSingleQuotes(std::string_view text)
    {
        return std::string { "'" }.append(text).append("'");
    }

    /// @return A text with its single quotes in double quotes, and all else in single quotes.
    [[nodiscard]] WrittenWord inBothQuotes(std::string_view text)
    {
        auto result = WrittenWord {};
        while (!text.empty())
        {
            auto const isApostrophe = text.front() == '\'';
            auto const end = isApostrophe ? text.find_first_not_of('\'') : text.find('\'');
            auto const part = text.substr(0, end);
            result.text += isApostrophe ? syntax::quotedText(part) : inSingleQuotes(part);
            result.quotes = isApostrophe ? WordQuotes::Double : WordQuotes::Single;
            text.remove_prefix(part.size());
        }
        return result;
    }
} // namespace

std::optional<WordText> readWord(std::string_view written)
{
    constexpr auto Front = std::string_view { "cat " };
    auto diagnostics = Diagnostics { "" };
    auto const line = syntax::parseLine(std::string { Front }.append(written), NoNames {}, diagnostics);
    if (diagnostics.hasErrors() || line.parts.size() != 1 || line.parts.front().file.statements.size() != 1
        || !line.parts.front().file.comments.empty())
        return std::nullopt;
    auto const* const statement =
        std::get_if<syntax::ExprStmt>(&line.parts.front().file.statements.front()->node);
    auto const* const command =
        statement == nullptr ? nullptr : std::get_if<syntax::CommandExpr>(&statement->expr->node);
    if (command == nullptr || command->stages.size() != 1)
        return std::nullopt;
    auto const* const program = std::get_if<syntax::ProgramStage>(&command->stages.front());
    if (program == nullptr || program->arguments.size() != 1 || !program->redirects.empty())
        return std::nullopt;
    auto const& argument = program->arguments.front();
    if (argument.kind != syntax::ArgumentKind::Word)
        return std::nullopt;

    auto word = WordText {};
    for (auto const& part: argument.parts)
    {
        auto const* const quoted = part.kind == syntax::WordPartKind::Quoted
                                       ? std::get_if<syntax::StringLit>(&part.value->node)
                                       : nullptr;
        if (quoted != nullptr)
        {
            word.text += quoted->value;
        }
        else if (part.kind == syntax::WordPartKind::Text)
        {
            word.text += part.text;
        }
        else if (part.kind == syntax::WordPartKind::Home)
        {
            word.tilde = Tilde::Home;
            word.text += "~" + part.text;
        }
        else
        {
            return std::nullopt;
        }
    }
    return word;
}

std::optional<WrittenWord> writeWord(WordText const& word, WordQuotes quotes)
{
    // In quotes, a `~` is an ordinary character, so what stands for the home directory stays in front.
    auto const text = std::string_view { word.text };
    auto const slash = word.tilde == Tilde::Home ? text.find('/') : std::string_view::npos;
    auto const home = text.substr(0, slash == std::string_view::npos ? 0 : slash + 1);
    auto const rest = text.substr(home.size());

    auto const plain = WrittenWord { .text = std::string { rest }, .quotes = WordQuotes::None };
    auto const inDouble = WrittenWord { .text = syntax::quotedText(rest), .quotes = WordQuotes::Double };
    auto const inSingle = WrittenWord { .text = inSingleQuotes(rest), .quotes = WordQuotes::Single };
    auto forms = std::array { plain, inDouble, inSingle, inBothQuotes(rest) };
    // First those that the user has opened. What needs none gets them all the same then.
    if (quotes == WordQuotes::Single)
        std::ranges::swap(forms[0], forms[2]);
    else if (quotes != WordQuotes::None)
        std::ranges::swap(forms[0], forms[1]);
    for (auto& form: forms)
    {
        form.text.insert(0, home);
        if (readWord(form.text) == word)
            return std::move(form);
    }
    return std::nullopt;
}

} // namespace endo::ide
