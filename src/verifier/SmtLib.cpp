// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <format>
#include <ranges>
#include <set>
#include <utility>

#include <verifier/SmtLib.hpp>

namespace endo::verifier
{

namespace
{
    /// How an operation is written.
    struct OperationName
    {
        Operation operation {};
        std::string_view name;
    };

    constexpr auto OperationNames = std::to_array<OperationName>({
        { .operation = Operation::Add, .name = "+" },
        { .operation = Operation::Subtract, .name = "-" },
        { .operation = Operation::Multiply, .name = "*" },
        { .operation = Operation::Divide, .name = "div" },
        { .operation = Operation::Less, .name = "<" },
        { .operation = Operation::AtMost, .name = "<=" },
        { .operation = Operation::Equal, .name = "=" },
        { .operation = Operation::Not, .name = "not" },
        { .operation = Operation::And, .name = "and" },
        { .operation = Operation::Or, .name = "or" },
        { .operation = Operation::Choose, .name = "ite" },
    });

    [[nodiscard]] std::string_view nameOf(Sort sort) noexcept
    {
        switch (sort)
        {
            case Sort::Integer: return "Int";
            case Sort::Truth: return "Bool";
            case Sort::Float32: return "(_ FloatingPoint 8 24)";
            case Sort::Float64: return "(_ FloatingPoint 11 53)";
            case Sort::Value: break;
        }
        return "Value";
    }

    [[nodiscard]] std::string nameOf(TermId id)
    {
        return std::format("t{}", std::to_underlying(id));
    }

    /// @return A negative number as a call, since the format has no other way.
    [[nodiscard]] std::string numberOf(std::string_view digits)
    {
        return digits.starts_with('-') ? std::format("(- {})", digits.substr(1)) : std::string { digits };
    }

    [[nodiscard]] std::string definitionOf(Term const& term)
    {
        if (term.operation == Operation::True)
            return "true";
        if (term.operation == Operation::Number)
            return numberOf(term.text);
        auto const isTheory = term.operation == Operation::Theory;
        if (isTheory && term.parts.empty())
            return term.text;
        auto const isApply = term.operation == Operation::Apply;
        if (isApply && term.parts.empty())
            return std::format("|{}|", term.text);
        auto text = std::string { "(" };
        if (isApply)
            text += std::format("|{}|", term.text);
        else if (isTheory)
            text += term.text;
        else
            text += std::ranges::find(OperationNames, term.operation, &OperationName::operation)->name;
        for (auto const part: term.parts)
            text += " " + nameOf(part);
        return text + ")";
    }

    /// A value that is worth showing if a claim is wrong.
    struct Shown
    {
        TermId term {};
        std::string name;
    };

    /// @return The numbers, truth values and lengths of names among the terms of a question.
    [[nodiscard]] std::vector<Shown> shownIn(Terms const& terms, std::span<TermId const> needed)
    {
        auto shown = std::vector<Shown> {};
        for (auto const id: needed)
        {
            auto const& term = terms[id];
            auto const isValue = term.operation == Operation::Symbol || term.operation == Operation::Apply;
            if (isValue && term.sort != Sort::Value && !terms.nameOf(id).empty())
                shown.push_back({ .term = id, .name = std::string { terms.nameOf(id) } });
            else if (term.operation == Operation::Apply && term.text == "length"
                     && !terms.nameOf(term.parts.front()).empty())
                shown.push_back(
                    { .term = id, .name = std::format("length {}", terms.nameOf(term.parts.front())) });
        }
        return shown;
    }

    [[nodiscard]] std::vector<TermId> termsOf(Terms const& terms, Question const& question)
    {
        return neededFor(terms, std::array { question.path, *question.claim });
    }

    /// Takes the next value of an answer such as `((t1 (- 5)) (t2 true))`.
    /// @param rest What is left, from the name of the value on.
    [[nodiscard]] std::string takeValue(std::string_view& rest)
    {
        auto const end = [&] {
            auto depth = 0;
            for (auto const& [index, character]: std::views::enumerate(rest))
            {
                depth += character == '(' ? 1 : 0;
                if (character == ')' && depth-- == 0)
                    return static_cast<std::size_t>(index);
            }
            return rest.size();
        }();
        auto value = std::string { rest.substr(0, end) };
        rest.remove_prefix(end);
        if (value.starts_with("(- "))
            value = "-" + value.substr(3, value.size() - 4);
        return value;
    }

    /// @param value A float as the solver writes it: `(fp #b0 #x7f #b000…)`, or by its name, `(_ -oo 11 53)`.
    /// @return It as Endo writes it.
    [[nodiscard]] std::string floatIn(std::string_view value, Sort sort)
    {
        constexpr auto Named = std::to_array<std::pair<std::string_view, std::string_view>>({
            { "(_ +oo", "inf" },
            { "(_ -oo", "-inf" },
            { "(_ +zero", "0.0" },
            { "(_ -zero", "-0.0" },
        });
        for (auto const& [start, text]: Named)
            if (value.starts_with(start))
                return std::string { text };
        auto bits = std::uint64_t { 0 };
        auto step = 0U;
        for (auto const character: value)
        {
            if (character == '#' || character == ' ' || character == ')')
            {
                step = 0;
            }
            else if (step == 0 && (character == 'b' || character == 'x'))
            {
                step = character == 'b' ? 1 : 4;
            }
            else if (step != 0)
            {
                auto const digit = character <= '9' ? character - '0' : (character | 0x20) - 'a' + 10;
                bits = (bits << step) | static_cast<std::uint64_t>(digit);
            }
        }
        auto text = sort == Sort::Float32
                        ? std::format("{}", std::bit_cast<float>(static_cast<std::uint32_t>(bits)))
                        : std::format("{}", std::bit_cast<double>(bits));
        return text.find_first_of(".en") == std::string::npos ? text + ".0" : text;
    }
} // namespace

std::string toSmtLib(Terms const& terms, Question const& question, SolverLimits const& limits)
{
    auto script = std::format("(set-option :produce-models true)\n(set-option :rlimit {})\n"
                              "(declare-sort Value 0)\n",
                              limits.steps);
    auto const needed = termsOf(terms, question);
    auto functions = std::set<std::string_view> {};
    for (auto const id: needed)
    {
        auto const& term = terms[id];
        if (term.operation == Operation::Apply && functions.insert(term.text).second)
        {
            auto parameters = std::string {};
            for (auto const part: term.parts)
                parameters += std::format("{}{}", parameters.empty() ? "" : " ", nameOf(terms[part].sort));
            script += std::format("(declare-fun |{}| ({}) {})\n", term.text, parameters, nameOf(term.sort));
        }
        if (term.operation == Operation::Symbol)
            script += std::format("(declare-const {} {})\n", nameOf(id), nameOf(term.sort));
        else
            script +=
                std::format("(define-fun {} () {} {})\n", nameOf(id), nameOf(term.sort), definitionOf(term));
    }
    for (auto const id: needed)
        for (auto const fact: terms.factsAbout(id))
            script += std::format("(assert {})\n", nameOf(fact));
    script += std::format(
        "(assert {})\n(assert (not {}))\n(check-sat)\n", nameOf(question.path), nameOf(*question.claim));
    auto names = std::string {};
    for (auto const& each: shownIn(terms, needed))
        names += std::format("{}{}", names.empty() ? "" : " ", nameOf(each.term));
    if (!names.empty())
        script += std::format("(get-value ({}))\n", names);
    return script;
}

std::expected<Verdict, SolverError> readAnswer(Terms const& terms,
                                               Question const& question,
                                               std::string_view output)
{
    auto const end = std::min(output.find_first_of("\r\n"), output.size());
    auto const answer = output.substr(0, end);
    if (answer == "unsat")
        return Verdict { .answer = Answer::Proven, .example = {}, .reason = {} };
    if (answer == "unknown" || answer == "timeout")
        return Verdict { .answer = Answer::Unknown,
                         .example = {},
                         .reason = answer == "timeout" ? "it took too long" : "the solver gave up" };
    if (answer != "sat")
        return std::unexpected(SolverError::NotUnderstood);

    auto verdict = Verdict { .answer = Answer::Disproven, .example = {}, .reason = {} };
    auto rest = output.substr(end);
    for (auto const& each: shownIn(terms, termsOf(terms, question)))
    {
        auto const start = std::format("({} ", nameOf(each.term));
        auto const at = rest.find(start);
        if (at == std::string_view::npos)
            return std::unexpected(SolverError::NotUnderstood);
        rest.remove_prefix(at + start.size());
        auto const value = takeValue(rest);
        auto const sort = terms[each.term].sort;
        auto const isFloat = sort == Sort::Float32 || sort == Sort::Float64;
        verdict.example.push_back({ .name = each.name, .value = isFloat ? floatIn(value, sort) : value });
    }
    return verdict;
}

} // namespace endo::verifier
