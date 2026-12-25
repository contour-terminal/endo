// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <frontend/syntax/Printer.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The spelling of each BinaryOp, in its order.
    constexpr auto BinaryOpNames = std::to_array<std::string_view>({
        "<-", "|>", ">>", "<<", "||", "&&", "::", "@", "==", "!=", "<",
        "<=", ">",  ">=", "+",  "-",  "*",  "/",  "%", "**", "?|",
    });
    static_assert(BinaryOpNames.size() == static_cast<std::size_t>(BinaryOp::Default) + 1);

    /// The spelling of each UnaryOp, in its order.
    constexpr auto UnaryOpNames = std::to_array<std::string_view>({ "-", "!", "?" });

    /// The word behind `let` for each LetKind, in its order.
    constexpr auto LetKindNames = std::to_array<std::string_view>({ "", "mut", "use", "manual" });

    /// The word behind `let` for each Visibility, in its order.
    constexpr auto VisibilityNames = std::to_array<std::string_view>({ "", "private", "export" });

    /// The word of each ClauseKind, in its order.
    constexpr auto ClauseNames =
        std::to_array<std::string_view>({ "requires", "ensures", "invariant", "decreases" });

    /// The spelling of each RedirectKind, in its order.
    constexpr auto RedirectNames =
        std::to_array<std::string_view>({ "<", ">", ">>", "2>", "2>>", "&>", "&>>", "2>&1", ">&2" });

    /// What a stage is called for each ProgramKind, in its order.
    constexpr auto ProgramKindNames = std::to_array<std::string_view>({ "run", "run-path", "run-quoted" });

    /// What an argument is called for each ArgumentKind, in its order.
    constexpr auto ArgumentKindNames = std::to_array<std::string_view>({ "word", "value", "splat", "split" });

    /// What stands in front of a parameter for each Passing, in its order.
    constexpr auto PassingNames = std::to_array<std::string_view>({ "", "mut ", "own " });

    /// The name of a quantity in the printed form, in the order of Quantity.
    constexpr auto QuantityNames = std::to_array<std::string_view>({ "size", "time" });

    /// @return The element of a table whose order is that of an enumeration.
    template <typename Table, typename Enum>
    [[nodiscard]] constexpr auto const& entryOf(Table const& table, Enum value) noexcept
    {
        return table[static_cast<std::size_t>(value)];
    }

    /// Writes the nodes. Each overload of write() appends one kind of node.
    class Writer
    {
      public:
        /// @return What was written.
        [[nodiscard]] std::string take() && { return std::move(_text); }

        void write(std::string_view text) { _text += text; }

        /// Any node.
        template <typename Tree>
            requires detail::IsNode<Tree>
        void write(Tree const& tree)
        {
            std::visit([this](auto const& node) { this->write(node); }, tree.node);
        }

        /// A child; writes nothing if there is none.
        template <typename Tree>
        void write(std::unique_ptr<Tree> const& tree)
        {
            if (tree)
                write(*tree);
        }

        void write(NamedType const& type)
        {
            if (type.arguments.empty())
                write(type.name);
            else
                list(type.name, type.arguments);
        }

        void write(TickType const& type) { tick(type.name); }

        void write(UnitType const& /*type*/) { write("()"); }

        void write(TupleType const& type) { list("tuple", type.elements); }

        void write(FunctionTypeParameter const& parameter)
        {
            write(parameter.passing);
            if (parameter.name.empty())
                write(parameter.type);
            else
                list(":", parameter.name, parameter.type);
        }

        /// The word of a parameter that is not only looked at.
        void write(Passing passing) { write(entryOf(PassingNames, passing)); }

        void write(FunctionType const& type) { list("->", type.parameters, type.result, type.uses); }

        void write(EffectList const& uses)
        {
            if (uses.effects.empty())
                write("(uses none)");
            else
                list("uses", uses.effects);
        }

        void write(Effect const& effect) { write(effect.text()); }

        void write(ConditionedType const& type) { list("where", type.base, type.condition); }

        void write(ValueArgument const& argument) { write(argument.value); }

        void write(ErrorType const& /*type*/) { write("(error)"); }

        void write(WildcardPattern const& /*pattern*/) { write("_"); }

        void write(NamePattern const& pattern) { write(pattern.name); }

        void write(LiteralPattern const& pattern) { write(pattern.literal); }

        void write(TuplePattern const& pattern) { list("tuple", pattern.elements); }

        void write(ConstructorPattern const& pattern)
        {
            if (pattern.argument)
                list(pattern.name, pattern.argument);
            else
                write(pattern.name);
        }

        void write(ListPattern const& pattern) { list("list", pattern.elements); }

        void write(ConsPattern const& pattern) { list("::", pattern.head, pattern.tail); }

        void write(FieldPattern const& field) { writeField(field, field.pattern); }

        void write(RecordPattern const& pattern)
        {
            if (pattern.others == OtherFields::Ignored)
                list("record", pattern.fields, "_");
            else
                list("record", pattern.fields);
        }

        void write(OrPattern const& pattern) { list("|", pattern.alternatives); }

        void write(AsPattern const& pattern) { list("as", pattern.pattern, pattern.name); }

        void write(ErrorPattern const& /*pattern*/) { write("(error)"); }

        void write(NumberLit const& literal)
        {
            if (literal.unit)
            {
                auto const& unit = entryOf(UnitInfos, *literal.unit);
                list(entryOf(QuantityNames, unit.quantity), literal.text, unit.name);
            }
            else
            {
                write(literal.text);
            }
        }

        void write(StringLit const& literal) { quote(literal.value); }

        void write(BoolLit const& literal) { write(literal.value ? "true" : "false"); }

        void write(UnitLit const& /*literal*/) { write("()"); }

        void write(Name const& name) { write(name.name); }

        void write(BuiltinName const& name) { write(name.name); }

        void write(ValueParameter const& parameter) { tick(parameter.name); }

        void write(ValueFulfils const& node) { list("fulfils", node.name, node.value, node.values); }

        void write(Placeholder const& /*placeholder*/) { write("_"); }

        void write(PlaceholderLambda const& lambda) { list("lambda", "_", lambda.body); }

        void write(Paren const& paren)
        {
            if (paren.lending)
                list("mut", paren.inner);
            else
                write(paren.inner);
        }

        void write(Tuple const& tuple) { list("tuple", tuple.elements); }

        void write(List const& elements) { list("list", elements.elements); }

        void write(Range const& range) { list("range", range.first, range.step, range.last); }

        void write(Generator const& generator)
        {
            sequence(generator.pattern, generator.source, generator.guard);
        }

        void write(Comprehension const& comprehension)
        {
            list("comprehension", comprehension.generators, comprehension.body);
        }

        void write(FieldInit const& field) { writeField(field, field.value); }

        /// @param value What stands behind the `=`, if anything does.
        template <typename Field, typename Value>
        void writeField(Field const& field, Value const& value)
        {
            if (field.form == FieldForm::Bare)
                list(field.name);
            else
                list(field.name, value);
        }

        void write(Record const& record) { list("record", record.fields); }

        void write(Update const& update) { list("update", update.base, update.fields); }

        void write(Interpolation const& string) { list("interpolate", string.parts); }

        void write(Unary const& unary) { list(entryOf(UnaryOpNames, unary.op), unary.operand); }

        void write(Binary const& binary)
        {
            list(entryOf(BinaryOpNames, binary.op), binary.left, binary.right);
        }

        void write(Call const& call) { list("call", call.callee, call.arguments); }

        void write(Index const& index) { list("index", index.base, index.index); }

        void write(Field const& field)
        {
            list(field.access == FieldAccess::Optional ? "?." : ".", field.base, field.name);
        }

        void write(Parameter const& parameter)
        {
            if (parameter.kind == ParameterKind::Variadic)
                write("...");
            write(parameter.passing);
            if (parameter.type)
                list(":", parameter.pattern, parameter.type);
            else
                write(parameter.pattern);
        }

        void write(Lambda const& lambda)
        {
            if (lambda.type)
                list("lambda", lambda.parameters, ":", lambda.type, lambda.body);
            else
                list("lambda", lambda.parameters, lambda.body);
        }

        void write(If const& conditional) { branches(conditional.branches, conditional.otherwise); }

        void write(Arm const& arm)
        {
            if (arm.guard)
                list("arm", arm.pattern, "when", arm.guard, arm.body);
            else
                list("arm", arm.pattern, arm.body);
        }

        void write(Match const& match) { list("match", match.subject, match.arms); }

        void write(TryWith const& attempt) { list("try", attempt.body, "with", attempt.arms); }

        void write(TryFinally const& attempt) { list("try", attempt.body, "finally", attempt.cleanup); }

        void write(Lazy const& lazy) { list("lazy", lazy.body); }

        void write(Seq const& sequence) { list("seq", sequence.body); }

        void write(LetIn const& let) { list("in", let.definition, let.body); }

        void write(Block const& block) { list("block", block.statements); }

        void write(CommandExpr const& command)
        {
            write(command.placement == JobPlacement::Background ? "(command background" : "(command");
            if (!command.env.empty())
            {
                write(" ");
                list("env", command.env);
            }
            if (command.input)
            {
                write(" ");
                list("input", command.input);
            }
            sequenceBehind(command.stages);
            write(")");
        }

        void write(WordList const& list) { this->list("words", list.words); }

        void write(Stage const& stage)
        {
            std::visit([this](auto const& kind) { this->write(kind); }, stage);
        }

        void write(ProgramStage const& stage)
        {
            list(entryOf(ProgramKindNames, stage.kind), stage.program, stage.arguments, stage.redirects);
        }

        void write(FunctionStage const& stage) { list("function", stage.function); }

        void write(CommandArgument const& argument)
        {
            auto const isPlain = argument.parts.size() == 1 && argument.parts[0].kind == WordPartKind::Text;
            if (isPlain)
                write(argument.parts[0].text);
            else
                list(entryOf(ArgumentKindNames, argument.kind), argument.parts, argument.value);
        }

        void write(WordPart const& part)
        {
            switch (part.kind)
            {
                case WordPartKind::Text: write(part.text); break;
                case WordPartKind::Home:
                    write(part.text.empty() ? "(home)" : std::format("(home {})", part.text));
                    break;
                case WordPartKind::Glob: list("glob", part.text); break;
                case WordPartKind::Braces:
                    list(part.matching == FileMatching::Possible ? "braces*" : "braces", part.text);
                    break;
                case WordPartKind::Quoted:
                case WordPartKind::Interpolated: write(part.value); break;
                case WordPartKind::Expansion: list("expansion", part.value); break;
            }
        }

        void write(Redirect const& redirect)
        {
            if (redirect.target)
                list(entryOf(RedirectNames, redirect.kind), *redirect.target);
            else
                list(entryOf(RedirectNames, redirect.kind));
        }

        void write(EnvBinding const& binding) { list(binding.name, binding.value); }

        void write(Unreachable const& /*expr*/) { write("(unreachable)"); }

        void write(ErrorExpr const& /*expr*/) { write("(error)"); }

        void write(ExprStmt const& statement) { write(statement.expr); }

        void write(Clause const& clause) { list(entryOf(ClauseNames, clause.kind), clause.condition); }

        void write(Binding const& binding)
        {
            sequence(binding.target);
            if (!binding.parameters.empty())
                sequenceBehind(Parameters { binding.parameters });
            if (binding.type)
            {
                sequenceBehind(":");
                sequenceBehind(binding.type);
            }
            sequenceBehind(binding.clauses);
            sequenceBehind(binding.body);
        }

        void write(Let const& let)
        {
            auto const kind = entryOf(LetKindNames, let.kind);
            auto const recursion = std::string_view { let.recursion == Recursion::Recursive ? "rec" : "" };
            write("(let");
            for (auto const modifier: { entryOf(VisibilityNames, let.visibility), kind, recursion })
                if (!modifier.empty())
                    sequenceBehind(modifier);
            sequenceBehind(let.bindings.front());
            for (auto const& binding: let.bindings | std::views::drop(1))
            {
                sequenceBehind("and");
                sequenceBehind(binding);
            }
            write(")");
        }

        void write(While const& loop) { list("while", loop.condition, loop.clauses, loop.body); }

        void write(For const& loop) { list("for", loop.pattern, loop.source, loop.clauses, loop.body); }

        void write(Break const& /*statement*/) { write("(break)"); }

        void write(Continue const& /*statement*/) { write("(continue)"); }

        void write(Yield const& yield)
        {
            list(yield.kind == YieldKind::Sequence ? "yield!" : "yield", yield.value);
        }

        void write(Identifier const& identifier) { write(identifier.name); }

        void write(TypeParameter const& parameter)
        {
            auto const name = std::string { "'" } + parameter.name;
            if (parameter.type)
                list(":", name, parameter.type);
            else
                write(name);
        }

        void write(FieldDecl const& field)
        {
            write(field.changing ? "mut " : "");
            if (field.name.empty())
                write(field.type);
            else
                list(":", field.name, field.type);
        }

        void write(RecordDecl const& record) { list("record", record.fields); }

        void write(CaseDecl const& unionCase) { list(unionCase.name.name, unionCase.parts); }

        void write(UnionDecl const& cases) { list("union", cases.cases); }

        void write(AliasDecl const& alias) { write(alias.type); }

        void write(TypeDecl const& declaration)
        {
            auto const* const plain = declaration.owned ? "(type own" : "(type";
            auto const* const word = declaration.collected ? "(type gc" : plain;
            sequence(word, declaration.name, declaration.parameters);
            if (declaration.closing)
            {
                sequenceBehind("closed-by");
                sequenceBehind(declaration.closing);
            }
            std::visit([this](auto const& definition) { this->sequenceBehind(definition); },
                       declaration.definition);
            if (declaration.condition)
            {
                sequenceBehind("where");
                sequenceBehind(declaration.condition);
            }
            write(")");
        }

        void write(ModuleDecl const& declaration) { list("module", declaration.name, declaration.body); }

        void write(ImportStmt const& statement) { list("import", statement.module); }

        void write(OpenStmt const& statement) { list("open", statement.module, statement.names); }

        void write(Accessor const& accessor) { list("accessor", accessor.function); }

        void write(PropertyDecl const& property)
        {
            auto const visibility = entryOf(VisibilityNames, property.visibility);
            write("(property");
            if (!visibility.empty())
                sequenceBehind(visibility);
            sequenceBehind(property.name);
            sequenceBehind(property.accessors);
            write(")");
        }

        void write(Assert const& statement) { list("assert", statement.condition); }

        void write(Assume const& statement) { list("assume", statement.condition, statement.reason); }

        void write(ErrorStmt const& statement)
        {
            write("(error");
            for (auto const& name: statement.names)
                write(" " + name);
            write(")");
        }

      private:
        /// The parameters of a function, at least one; in parentheses, unlike those of a lambda.
        struct Parameters
        {
            std::span<Parameter const> parameters;
        };

        void write(Parameters const& list)
        {
            write("(");
            write(list.parameters.front());
            for (auto const& parameter: list.parameters | std::views::drop(1))
                sequenceBehind(parameter);
            write(")");
        }

        /// Writes a space and then an item.
        template <typename Item>
        void sequenceBehind(Item const& item)
        {
            write(" ");
            write(item);
        }

        /// Writes a space before each element.
        template <typename Element>
        void sequenceBehind(std::vector<Element> const& elements)
        {
            for (auto const& element: elements)
                sequenceBehind(element);
        }

        /// Writes a space before each clause.
        void sequenceBehind(Clauses const& clauses)
        {
            sequenceBehind(clauses.uses);
            sequenceBehind(clauses.conditions);
        }

        /// Writes nothing for a part that is not there.
        template <typename Part>
        void sequenceBehind(std::optional<Part> const& part)
        {
            if (part)
                sequenceBehind(*part);
        }

        /// Writes nothing for a child that is not there.
        template <typename Tree>
        void sequenceBehind(std::unique_ptr<Tree> const& tree)
        {
            if (!tree)
                return;
            write(" ");
            write(*tree);
        }

        /// Writes items with spaces between them.
        template <typename First, typename... Rest>
        void sequence(First const& first, Rest const&... rest)
        {
            write(first);
            (sequenceBehind(rest), ...);
        }

        /// Writes `(head item …)`.
        template <typename... Items>
        void list(std::string_view head, Items const&... items)
        {
            write("(");
            sequence(head, items...);
            write(")");
        }

        /// Writes each branch in the `else` of the one before it.
        void branches(std::span<Branch const> rest, ExprPtr const& otherwise)
        {
            auto opening = std::string_view { "(if" };
            for (auto const& branch: rest)
            {
                sequence(opening, branch.condition, branch.body);
                opening = " (if";
            }
            sequenceBehind(otherwise);
            _text.append(rest.size(), ')');
        }

        void tick(std::string_view name)
        {
            write("'");
            write(name);
        }

        void quote(std::string_view text)
        {
            struct Escape
            {
                char character;
                std::string_view written;
            };

            static constexpr auto Escapes = std::array {
                Escape { .character = '"', .written = "\\\"" },
                Escape { .character = '\\', .written = "\\\\" },
                Escape { .character = '\n', .written = "\\n" },
                Escape { .character = '\r', .written = "\\r" },
                Escape { .character = '\t', .written = "\\t" },
            };
            write("\"");
            for (auto const character: text)
            {
                auto const* const escape = findRow(Escapes, character, &Escape::character);
                if (escape != nullptr)
                    write(escape->written);
                else
                    _text += character;
            }
            write("\"");
        }

        std::string _text;
    };
} // namespace

std::string print(File const& file)
{
    auto writer = Writer {};
    auto separator = std::string_view {};
    if (file.uses)
    {
        writer.write(*file.uses);
        separator = "\n";
    }
    if (file.proof)
    {
        writer.write(separator);
        writer.write(file.proof->wish == ProofWish::Required ? "(requires proof)" : "(without proof)");
        separator = "\n";
    }
    for (auto const& statement: file.statements)
    {
        writer.write(separator);
        writer.write(statement);
        separator = "\n";
    }
    return std::move(writer).take();
}

} // namespace endo::frontend::syntax
