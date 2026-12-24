// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>

/// Lines behind a mistake, which belong to it or not. They are read as an init.endo, as one text at the
/// prompt and line by line there.
namespace endo::frontend::testing
{

/// A statement with a mistake, and lines behind it.
struct RefusedLines
{
    /// The lines. Each `mark` is in a line that must not run, `free` and `ok` in one that has to.
    std::string_view source;
    /// What does not run of it in an init.endo, as `1-3 faulty`; empty if there are more messages than that.
    std::string_view leftOut;
};

inline constexpr auto RefusedSamples = std::to_array<RefusedLines>({
    RefusedLines { "& cat <<EOF\n& echo mark\nlet mark = 1\nEOF\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "& cat <<'END'\n& echo mark\nEND\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "cat <<EOF\n& echo mark\nEOF\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let ok = 1\nlet a = nowhere <<EOF\n& echo mark\nEOF\n", "2-4 faulty" },
    RefusedLines { "let a = (& cat <<EOF\n& echo mark\nEOF\n)?\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "if true; then\n& echo mark\nfi\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "try\n& echo mark\nwith _ -> ()\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "try\n& echo mark\nfinally ()\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "try\n& a\nfinally\n& echo mark\n& echo mark\nlet ok = 1\n", "1-5 faulty" },
    RefusedLines { "& nowhere (1 +) &&\n& echo a\n& echo mark\n\n& echo free\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "& nowhere (1 +); function foo\n& echo mark\nend\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "function foo\nif true\n& echo (a)\nend\n& echo mark\nend\nlet ok = 1\n", "1-6 faulty" },
    RefusedLines { "function foo\nif true\n& a\nend\n\n& echo mark\nend\nlet ok = 1\n", "1-7 faulty" },
    RefusedLines { "function foo\nif true\n& a\nelse if true\n& b\nend\nend\nlet ok = 1\n", "1-7 faulty" },
    RefusedLines { "foo ()\n{\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "function foo\n& echo mark\nend\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "function foo\n{\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "function foo {\n& echo mark\n}\nlet ok = 1\n", "1-2 faulty, 3-3 faulty" },
    // Lines that belong to no statement, since they are indented.
    RefusedLines { "let a = [\n  & echo mark\n  & echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = [\n  & echo mark\n  # note\n\n  & echo mark\n  & echo mark\nlet ok = 1\n",
                   "1-6 faulty" },
    RefusedLines { "let ok = 1\nlet a = [\n  & echo mark\n  & echo mark\n", "2-4 faulty" },
    RefusedLines { "let a = [\n  & echo mark\n  & echo mark\n]\n& echo free\nlet ok = 1\n", "1-4 faulty" },
    // Braces in a word do not end the body of a function, nor does an 'if' keep it from ending.
    RefusedLines { "function foo\n& echo {a}\n& echo mark\nend\n& echo free\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "function foo\n{\nif a; then\n& echo mark\nfi\n}\n& echo free\nlet ok = 1\n",
                   "1-6 faulty" },
    RefusedLines { "function foo {\n& echo (mark\n& echo mark\n}\n& echo free\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "& cat <<EOF\n& echo mark\nEOF\n& echo free\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "for x in a; do\n& echo mark\ndone\n& echo free\nlet ok = 1\n", "1-3 faulty" },
    // A command can be an element of what is open, a definition cannot.
    RefusedLines { "let a = [\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "nowhere (1,\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
    RefusedLines { "& nowhere (1 +) &&\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
    RefusedLines { "& nowhere (1 +) |\n& echo mark\nlet ok = 1\n", "1-2 faulty" },
    RefusedLines { "let a = [\n& echo mark\n& echo mark\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "let a = [|\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = (\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = {\n& echo mark\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = [\n& echo mark;\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = [\n& echo mark &\n& echo mark\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "let a = [\r\n& echo mark\r\n& echo mark\r\nlet ok = 1\r\n", "1-3 faulty" },
    // A block that goes on behind the `do` or `then`, and brackets in a body.
    RefusedLines { "for x in a; do & echo mark\n& echo mark\ndone\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "function foo\n& echo (mark)\n& echo mark\nend\nlet ok = 1\n", "1-4 faulty" },
    // An empty line does not end the body of a function or loop.
    RefusedLines { "function foo\n& echo mark\n\n& echo mark\nend\nlet ok = 1\n", "1-5 faulty" },
    RefusedLines { "function foo {\n& echo mark\n\n& echo mark\n}\nlet ok = 1\n", "1-4 faulty, 5-5 faulty" },
    RefusedLines { "function foo\n{\n& echo mark\n\n& echo mark\n}\nlet ok = 1\n", "1-6 faulty" },
    RefusedLines { "for x in a; do\n& echo mark\n\n& echo mark\ndone\nlet ok = 1\n", "1-5 faulty" },
    // Nor does a definition in a body behind another mistake.
    RefusedLines { "function foo {\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-4 faulty, 5-5 faulty" },
    RefusedLines { "function foo\n{\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-5 faulty, 6-6 faulty" },
    RefusedLines { "foo () {\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-4 faulty, 5-5 faulty" },
    RefusedLines { "foo()\n{\n& nowhere (1 +)\nlet z = 1\n& echo mark\n}\nlet ok = 1\n",
                   "1-5 faulty, 6-6 faulty" },
    RefusedLines { "try\n& echo mark\n\n& echo mark\nwith _ -> ()\nlet ok = 1\n", "1-5 faulty" },
    RefusedLines { "try\n& echo mark\nwith _ ->\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "try\n& echo mark\nfinally\n& echo mark\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "try\n& echo mark\nwith\n| _ -> & echo mark\nfinally\n& echo mark\nlet ok = 1\n",
                   "1-6 faulty" },
    // `do` and `then` at the start of a line, with a command behind them.
    RefusedLines { "for x in a b\ndo & echo mark\n& echo mark\ndone\n& echo free\nlet ok = 1\n",
                   "1-4 faulty" },
    RefusedLines { "for x in a b\ndo echo mark\necho mark\ndone\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "while true\ndo echo mark\necho mark\ndone\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "for x in $(ls)\ndo echo mark\necho mark\ndone\n& echo free\nlet ok = 1\n", "" },
    RefusedLines {
        "if [ -f x ]\nthen echo mark\necho mark\nelse echo mark\necho mark\nfi\n& echo free\nlet ok = 1\n",
        "" },
    RefusedLines { "if test -f x\nthen & echo mark\n& echo mark\nfi\n& echo free\nlet ok = 1\n", "" },
    RefusedLines {
        "for x in a; do\nfor y in b\ndo & echo mark\ndone\n& echo mark\ndone\n& echo free\nlet ok = 1\n",
        "1-6 faulty" },
    RefusedLines {
        "for x in a b\ndo\nif test -f $x\nthen & echo mark\nfi\n& echo mark\ndone\n& echo free\nlet ok = 1\n",
        "" },
    RefusedLines { "foo() {\nif test -f x\nthen echo mark\nfi\necho mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "while read x; do\nif test -f $x\nthen echo mark\nelse echo mark\nfi\necho mark\ndone\n& "
                   "echo free\nlet ok = 1\n",
                   "" },
    // The `{` below the name of a function.
    RefusedLines { "foo ()\n{\n    & echo mark\n}\n& echo free\nlet ok = 1\n", "1-4 faulty" },
    RefusedLines { "foo ()\n\n{\n& echo mark\n}\n& echo free\nlet ok = 1\n", "1-5 faulty" },
    RefusedLines { "foo ()\n# note\n{\n& echo mark\n\n& echo mark\n}\n& echo free\nlet ok = 1\n",
                   "1-7 faulty" },
    RefusedLines { "my-foo ()\n{\n& echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo()\n{\n  local x=1\n  echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "function foo ()\n{\n& echo mark\n\n& echo mark\nlet z = 1\n}\n& echo free\nlet ok = 1\n",
                   "" },
    // A `}` that is no command ends nothing.
    RefusedLines { "foo() {\nsed s/}/x/ f\necho mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo() {\n& sed s/}/x/ f\n& echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo() {\n& echo a}b\n& echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo() {\n& grep } f\n\n& echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo() {\necho \"$x\"}\necho mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "function foo {\ntr { } < f\necho mark\n}\n& echo free\nlet ok = 1\n", "" },
    RefusedLines { "foo ()\n{\n& grep } f\n& echo mark\n}\n& echo free\nlet ok = 1\n", "" },
    // What stands in a text opens nothing.
    RefusedLines { "& nosuch 1 ) <<EOF\nDon't ( panic\nEOF\nlet free = 1\n\n& echo free\nlet ok = 1\n",
                   "1-3 faulty" },
    RefusedLines { "& echo ) <<EOF\nif x; then\nEOF\nlet free = 1\n\n& echo free\nlet ok = 1\n",
                   "1-3 faulty" },
    RefusedLines {
        "let q = nosuch 1 ) <<EOF\nsay \"hi\nnosuch 1 +\nEOF\nlet free = 1\n\n& echo free\nlet ok = 1\n",
        "1-4 faulty" },
    RefusedLines { "& echo ) \"abc\n}\ndef\"\nlet free = 1\n& echo free\nlet ok = 1\n", "1-3 faulty" },
    RefusedLines { "& echo ) \"abc\nnosuch 1 +\ndef\"\nlet free = 1\n\n& echo free\nlet ok = 1\n",
                   "1-3 faulty" },
    // An empty line ends an operand that is missing.
    RefusedLines { "let x = 1 +\n\n& echo free\n& echo free\nlet ok = 1\n", "1-1 faulty" },
    RefusedLines { "let f () =\n    nosuch 1 +\n\n& echo free\nlet ok = 1\n", "1-2 faulty" },
    RefusedLines { "let f () =\n    nosuch 1 +\n\n\nlet free = 1\n& echo free\nlet ok = 1\n", "1-2 faulty" },
    // A `<<` with a blank behind it, where the line is refused for its names or types only.
    RefusedLines { "let f () = cat << EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "println \"a\" << EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "(cat << EOF)\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "if true then cat << EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "let f () = cat <<- EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "let f () = cat << 'EOF'\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "filter << EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
    RefusedLines { "let x = cat << EOF\n& echo mark\nEOF\nlet ok = 1\n", "" },
});

/// @return A text in which each `mark` has the number of its line behind it.
[[nodiscard]] inline std::string withMarks(std::string_view source)
{
    auto result = std::string {};
    auto line = 1;
    while (!source.empty())
    {
        constexpr auto Mark = std::string_view { "mark" };
        auto const isMark = source.starts_with(Mark);
        auto const length = isMark ? Mark.size() : std::size_t { 1 };
        line += source.front() == '\n' ? 1 : 0;
        result += source.substr(0, length);
        if (isMark)
            result += std::to_string(line);
        source.remove_prefix(length);
    }
    return result;
}

} // namespace endo::frontend::testing
