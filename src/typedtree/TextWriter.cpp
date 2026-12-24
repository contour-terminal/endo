// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>

#include <typedtree/Text.hpp>
#include <typedtree/TextForms.hpp>
#include <typedtree/TextScalars.hpp>

namespace endo::typedtree
{

namespace
{
    using namespace text;

    /// Something still to be written, inside a form or behind it.
    struct GuardOf
    {
        ExprId condition {};
    };

    struct LambdaOf
    {
        RecName const* name;
        ExprId lambda {};
    };

    struct EndOfForm
    {
    };

    using Pending = std::variant<ExprId,
                                 PatternId,
                                 Arm const*,
                                 GuardOf,
                                 LambdaOf,
                                 CommandVariable const*,
                                 CommandInput const*,
                                 CommandStage const*,
                                 CommandArgument const*,
                                 Redirect const*,
                                 EndOfForm>;

    /// Writes a tree. Types, locals and marks get their numbers as they are written, which gives the order
    /// that the document asks for: the functions and `main` are written first, then `uses`, then the type
    /// declarations, and only then the list of types.
    class Writer
    {
      public:
        explicit Writer(Tree const& tree): _tree { tree } {}

        std::string run()
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, _tree.bindings().size()))
                writeBinding(BindingId { static_cast<uint32_t>(index) });
            writeMain();
            auto const definitions = std::exchange(_out, {});

            writeUses();
            auto const uses = std::exchange(_out, {});

            for (auto const& decl: _tree.typeDecls())
                writeTypeDecl(decl);
            auto const declarations = std::exchange(_out, {});

            writeTypes();
            auto const isSession = _tree.kind() == FileKind::Session;
            return std::format("(tree {} {} {}{}{}{}{}{})\n",
                               isSession ? SessionVersion : Version,
                               quote(_tree.fileName()),
                               wordOf(_tree.kind()),
                               hasOwnName() ? " " + quote(_tree.moduleName()) : std::string {},
                               _out,
                               uses,
                               declarations,
                               definitions);
        }

        /// @return The marks in the order in which run() has written them.
        [[nodiscard]] std::span<MarkId const> marks() const noexcept { return _marks; }

      private:
        /// @return Whether the name of the tree does not follow from that of its file.
        [[nodiscard]] bool hasOwnName() const
        {
            return _tree.kind() == FileKind::Session
                   || _tree.moduleName() != Tree { _tree.fileName(), _tree.kind() }.moduleName();
        }

        // {{{ layout

        /// Writes one token, with a space before it unless it starts a line or a form. A line was started
        /// before.
        void token(std::string_view token)
        {
            if (_out.back() != '(' && !_isAtLineStart)
                _out += ' ';
            _isAtLineStart = false;
            _out += token;
        }

        void open(std::string_view name = {})
        {
            token("(");
            _out += name;
        }

        /// Opens a form on a line of its own, inside the forms that were opened so before.
        void openLine(std::string_view name = {})
        {
            _out += '\n';
            ++_depth;
            _out.append(_depth * IndentWidth, ' ');
            _isAtLineStart = true;
            open(name);
        }

        void close() { _out += ')'; }

        void closeLine()
        {
            --_depth;
            close();
        }

        // }}}
        // {{{ parts of forms

        /// Writes the payload of an item: the parts behind its name.
        template <typename Item>
        void writeParts(Item const& item)
        {
            writeAll(FormOf<Item>.payload, item);
        }

        template <typename Parts, typename Item>
        void writeAll(Parts const& parts, Item const& item)
        {
            std::apply([&](auto const&... part) { (writePart(part, item), ...); }, parts);
        }

        template <typename Member>
        void writePart(Plain<Member> const& part, auto const& item)
        {
            write(std::invoke(part.member, item));
        }

        template <typename Member>
        void writePart(Binds<Member> const& part, auto const& item)
        {
            auto const local = std::invoke(part.member, item);
            _locals.try_emplace(local, static_cast<uint32_t>(_locals.size()));
            write(local);
        }

        template <typename Member>
        void writePart(Digits<Member> const& part, auto const& item)
        {
            token(std::invoke(part.member, item));
        }

        template <typename Member>
        void writePart(Rest<Member> const& part, auto const& item)
        {
            writeContent(std::invoke(part.member, item));
        }

        template <typename Member>
        void writePart(Flag<Member> const& part, auto const& item)
        {
            if (isSet(std::invoke(part.member, item)))
                token(part.word);
        }

        template <typename Member>
        void writePart(Clause<Member> const& part, auto const& item)
        {
            open(part.name);
            writeContent(std::invoke(part.member, item));
            close();
        }

        template <typename Member>
        void writePart(OptionalClause<Member> const& part, auto const& item)
        {
            if (auto const& content = std::invoke(part.member, item); hasContent(content))
                writePart(Clause { part.name, part.member }, item);
        }

        static bool isSet(bool value) { return value; }

        static bool isSet(CallPosition position) { return position == CallPosition::Tail; }

        static bool isSet(CommandPlacement placement) { return placement == CommandPlacement::Background; }

        template <typename Item>
        static bool hasContent(std::vector<Item> const& items)
        {
            return !items.empty();
        }

        template <typename Item>
        static bool hasContent(std::optional<Item> const& item)
        {
            return item.has_value();
        }

        template <typename Item>
        void writeContent(std::vector<Item> const& items)
        {
            for (Item const& item: items)
                write(item);
        }

        /// The captures, which stand in the order of their written numbers. A local is mentioned in them
        /// only after the first pass has given it its number, or in that pass, whose text is dropped.
        void writeContent(std::vector<LocalId> const& captures)
        {
            auto numbers = std::vector<uint32_t> {};
            std::ranges::transform(
                captures, std::back_inserter(numbers), [this](LocalId id) { return numberOf(id); });
            std::ranges::sort(numbers);
            for (auto const number: numbers)
                write(number);
        }

        /// The kinds of unchecked clauses, which stand in the order of their enumerators.
        void writeContent(std::vector<ClauseKind> const& kinds)
        {
            auto ordered = kinds;
            std::ranges::sort(ordered);
            for (auto const kind: ordered)
                write(kind);
        }

        template <typename Item>
        void writeContent(std::optional<Item> const& item)
        {
            write(*item);
        }

        template <typename Item>
        void writeContent(Item const& item)
        {
            write(item);
        }

        // }}}
        // {{{ how things look, by their type

        /// @return The new number of a local; its old one as long as no place that binds it was written.
        [[nodiscard]] uint32_t numberOf(LocalId id) const
        {
            auto const number = _locals.find(id);
            return number == _locals.end() ? std::to_underlying(id) : number->second;
        }

        void write(uint32_t number) { token(std::to_string(number)); }

        void write(BindingId id) { write(std::to_underlying(id)); }

        void write(TryId id) { write(std::to_underlying(id)); }

        void write(LocalId id) { write(numberOf(id)); }

        void write(TypeId id) { write(numberOf(id)); }

        void write(std::string const& value) { token(quote(value)); }

        void write(bool value) { token(value ? "true" : "false"); }

        void write(double value) { token(formatFloat(value, _floatWidth)); }

        void write(SourceRange const& range)
        {
            token(std::format("@{}:{}-{}:{}", range.line, range.column, range.endLine, range.endColumn));
        }

        template <WordEnum Enum>
        void write(Enum value)
        {
            token(wordOf(value));
        }

        /// Names of clauses are not words of the text form, but strings.
        void write(ClauseKind kind) { token(quote(wordOf(kind))); }

        void write(std::vector<std::string> const& names)
        {
            open();
            writeContent(names);
            close();
        }

        void write(Generic const& generic)
        {
            open();
            writeContent(generic);
            close();
        }

        /// A reference where only one kind can stand is written without its name.
        void write(TopLevelRef const& reference) { writeParts(reference); }

        void write(ImportRef const& reference) { writeParts(reference); }

        void write(BuiltinRef const& reference) { writeParts(reference); }

        void write(Target const& target) { writeReference(target); }

        void write(std::variant<LocalRef, TopLevelRef, ImportRef> const& target) { writeReference(target); }

        void writeReference(auto const& reference)
        {
            std::visit(
                [&]<typename Reference>(Reference const& target) {
                    open(NameOf<Reference>);
                    writeParts(target);
                    close();
                },
                reference);
        }

        void write(std::optional<TryId> const& target)
        {
            if (!target)
            {
                token("function");
                return;
            }
            open("try");
            write(*target);
            close();
        }

        void write(decltype(LiteralPattern::value) const& literal)
        {
            std::visit(
                [&]<typename Literal>(Literal const& value) {
                    if constexpr (std::is_same_v<Literal, UnitExpr>)
                        token(NameOf<UnitExpr>);
                    else
                        writeParts(value);
                },
                literal);
        }

        void write(Param const& param) { writeItem(param); }

        void write(LocalCleanup const& entry) { writeItem(entry); }

        void write(BindingCleanup const& entry) { writeItem(entry); }

        void writeItem(auto const& item)
        {
            open();
            writeParts(item);
            close();
        }

        // }}}
        // {{{ expressions

        /// Writes the parts that expressions and patterns have in common.
        void writeHead(auto const& node)
        {
            openLine(nodeInfo(node.kind).name);
            auto const* const primitive = std::get_if<PrimitiveType>(&_tree.types()[node.type]);
            _floatWidth =
                primitive && primitive->primitive == Primitive::F32 ? FloatWidth::F32 : FloatWidth::F64;
            std::visit([&](auto const& kind) { writeParts(kind); }, node.kind);
            write(node.type);
            write(node.range);
        }

        void writeMarks(std::vector<MarkId> const& marks)
        {
            if (marks.empty())
                return;
            open("marks");
            for (auto const mark: marks)
            {
                open();
                write(static_cast<uint32_t>(_marks.size()));
                _marks.push_back(mark);
                write(_tree.mark(mark).kind);
                close();
            }
            close();
        }

        /// Writes the start of something and adds what stands inside it.
        void start(ExprId id, std::vector<Pending>& inside)
        {
            auto const& expr = _tree.expr(id);
            writeHead(expr);
            std::visit([&]<typename Kind>(Kind const& kind) { writeAll(FormOf<Kind>.flags, kind); },
                       expr.kind);
            writeMarks(expr.marks);
            std::visit([&]<typename Kind>(Kind const& kind) { writeAll(FormOf<Kind>.clauses, kind); },
                       expr.kind);

            if (auto const* letRec = std::get_if<LetRecExpr>(&expr.kind))
                for (auto const index: std::views::iota(std::size_t { 0 }, letRec->names.size()))
                    inside.emplace_back(
                        LambdaOf { .name = &letRec->names[index], .lambda = expr.children[index] });
            else if (auto const* command = std::get_if<CommandExpr>(&expr.kind))
                addParts(*command, inside);
            else
                std::ranges::copy(expr.children, std::back_inserter(inside));
            std::ranges::transform(
                armsOf(expr), std::back_inserter(inside), [](Arm const& arm) { return &arm; });
        }

        void start(PatternId id, std::vector<Pending>& inside)
        {
            auto const& pattern = _tree.pattern(id);
            writeHead(pattern);
            std::ranges::copy(pattern.children, std::back_inserter(inside));
        }

        void start(Arm const* arm, std::vector<Pending>& inside)
        {
            openLine("arm");
            inside.emplace_back(arm->pattern);
            if (arm->guard)
                inside.emplace_back(GuardOf { *arm->guard });
            inside.emplace_back(arm->body);
        }

        void start(LambdaOf const& entry, std::vector<Pending>& inside)
        {
            openLine("rec");
            writeParts(*entry.name);
            inside.emplace_back(entry.lambda);
        }

        void start(GuardOf guard, std::vector<Pending>& inside)
        {
            openLine("guard");
            inside.emplace_back(guard.condition);
        }

        static void addParts(CommandExpr const& command, std::vector<Pending>& inside)
        {
            for (auto const& variable: command.variables)
                inside.emplace_back(&variable);
            if (command.input)
                inside.emplace_back(&*command.input);
            for (auto const& stage: command.stages)
                inside.emplace_back(&stage);
        }

        void start(CommandVariable const* variable, std::vector<Pending>& inside)
        {
            openLine(NameOf<CommandVariable>);
            writeParts(*variable);
            inside.emplace_back(variable->value);
        }

        void start(CommandInput const* input, std::vector<Pending>& inside)
        {
            openLine(NameOf<CommandInput>);
            writeParts(*input);
            inside.emplace_back(input->text);
        }

        void start(CommandStage const* stage, std::vector<Pending>& inside)
        {
            std::visit(
                [&]<typename Runs>(Runs const& runs) {
                    openLine(NameOf<Runs>);
                    writeParts(runs);
                },
                stage->runs);
            writeParts(*stage);
            if (auto const* program = std::get_if<ExternalProgram>(&stage->runs))
                inside.emplace_back(program->name);
            for (auto const& argument: stage->arguments)
                if (argument.pattern)
                    inside.emplace_back(&argument);
                else
                    inside.emplace_back(argument.value);
            for (auto const& redirect: stage->redirects)
                inside.emplace_back(&redirect);
        }

        /// Writes an argument that is a pattern; any other one is just its expression.
        void start(CommandArgument const* argument, std::vector<Pending>& inside)
        {
            openLine(NameOf<CommandPattern>);
            writeParts(*argument->pattern);
            inside.emplace_back(argument->value);
        }

        void start(Redirect const* redirect, std::vector<Pending>& inside)
        {
            openLine(NameOf<Redirect>);
            writeParts(*redirect);
            if (redirect->target)
                inside.emplace_back(*redirect->target);
        }

        /// Writes an expression and everything in it, without recursion.
        void writeExpr(ExprId root)
        {
            auto pending = std::vector<Pending> { root };
            auto inside = std::vector<Pending> {};
            while (!pending.empty())
            {
                auto const item = pending.back();
                pending.pop_back();
                if (std::holds_alternative<EndOfForm>(item))
                {
                    closeLine();
                    continue;
                }
                pending.emplace_back(EndOfForm {});
                inside.clear();
                std::visit(
                    [&]<typename Item>(Item const& started) {
                        if constexpr (!std::is_same_v<Item, EndOfForm>)
                            start(started, inside);
                    },
                    item);
                std::ranges::copy(inside | std::views::reverse, std::back_inserter(pending));
            }
        }

        // }}}
        // {{{ declarations

        /// Writes a function or `main`, which have locals of their own.
        ///
        /// A local can be mentioned before the place that binds it: in the captures of a `letRec` or the
        /// `cleanup` of a block. So everything is written twice, the first time only to number the locals.
        void writeWithLocals(auto const& writeAll)
        {
            _locals.clear();
            auto const size = _out.size();
            auto const marks = _marks.size();
            writeAll();
            _out.resize(size);
            _marks.resize(marks);
            writeAll();
        }

        void writeBinding(BindingId id)
        {
            auto const& binding = _tree.binding(id);
            if (auto const* function = std::get_if<Function>(&binding.definition))
            {
                auto const arity = static_cast<uint32_t>(function->params.size());
                writeWithLocals([&] {
                    writeNumbered(NumberedBinding<Function, Binding const&> {
                        .number = id,
                        .arity = arity,
                        .binding = binding,
                    });
                    writeExpr(function->body);
                    closeLine();
                });
                return;
            }
            writeNumbered(NumberedBinding<Value, Binding const&> { .number = id, .binding = binding });
            closeLine();
        }

        template <typename Definition>
        void writeNumbered(NumberedBinding<Definition, Binding const&> const& numbered)
        {
            openLine(NameOf<Definition>);
            writeParts(numbered);
        }

        void writeMain()
        {
            writeWithLocals([&] {
                openLine("main");
                writeParts(_tree.main());
                for (auto const statement: _tree.main().statements)
                    writeExpr(statement);
                closeLine();
            });
        }

        /// Modules stand as the `import` lines do; types, built-ins, imports and commands are each sorted by
        /// module and name, compared by bytes. So the types that only these entries mention are numbered in
        /// that order.
        void writeUses()
        {
            openLine("uses");
            for (auto const& module: _tree.usedModules())
                writeUsedName("module", module);
            auto const nameOfType = [](TypeDecl const* decl) {
                return std::tie(decl->module, decl->name);
            };
            for (auto const* type: sorted(_tree.usedTypes(), nameOfType))
                writeTypeDecl(*type);
            writeUsedFunctions<BuiltinRef>();
            writeUsedFunctions<ImportRef>();
            auto const nameOf = [](std::string const* command) -> std::string const& {
                return *command;
            };
            for (auto const* command: sorted(_tree.usedCommands(), nameOf))
                writeUsedName(NameOf<CommandExpr>, *command);
            closeLine();
        }

        /// Writes an entry of `uses` that has only a name.
        void writeUsedName(std::string_view form, std::string const& name)
        {
            openLine(form);
            write(name);
            closeLine();
        }

        /// Writes the entries of `uses` that refer to functions in one way.
        template <typename Reference>
        void writeUsedFunctions()
        {
            // References of one kind compare by module, then name.
            auto const referenceOf = [](UsedFunction const* used) -> ExternalRef const& {
                return used->target;
            };
            for (auto const* used: sorted(_tree.usedFunctions(), referenceOf))
            {
                auto const* const target = std::get_if<Reference>(&used->target);
                if (!target)
                    continue;
                openLine(NameOf<Reference>);
                writeParts(*target);
                writeParts(*used);
                closeLine();
            }
        }

        /// @return The items ordered by the key of each.
        template <typename Item, typename Key>
        static std::vector<Item const*> sorted(std::span<Item const> items, Key key)
        {
            auto result = std::vector<Item const*> {};
            std::ranges::transform(items, std::back_inserter(result), [](Item const& item) { return &item; });
            std::ranges::sort(result, std::ranges::less {}, key);
            return result;
        }

        void writeTypeDecl(TypeDecl const& decl)
        {
            openLine(std::visit([]<typename Parts>(Parts const& /*parts*/) { return NameOf<Parts>; },
                                decl.definition));
            writeParts(decl);
            if (auto const* record = std::get_if<RecordDecl>(&decl.definition))
                for (auto const& field: record->fields)
                {
                    openLine("field");
                    writeParts(field);
                    closeLine();
                }
            else if (auto const* alternatives = std::get_if<UnionDecl>(&decl.definition))
                for (auto const& alternative: alternatives->cases)
                    writeCase(alternative);
            closeLine();
        }

        void writeCase(UnionCase const& alternative)
        {
            openLine("case");
            writeParts(alternative);
            for (auto const& field: alternative.fields)
            {
                open("field");
                writeParts(field);
                close();
            }
            closeLine();
        }

        // }}}
        // {{{ types

        /// Gives a type a number the first time it is mentioned, after its parts.
        uint32_t numberOf(TypeId id)
        {
            if (auto const known = _typeNumbers.find(id); known != _typeNumbers.end())
                return known->second;
            auto const isNumbered = [&](TypeId type) {
                return _typeNumbers.contains(type);
            };
            auto pending = std::vector { id };
            while (!pending.empty())
            {
                auto const type = pending.back();
                auto const parts = partsOf(_tree.types()[type]);
                if (auto const missing = std::ranges::find_if_not(parts, isNumbered); missing != parts.end())
                {
                    pending.push_back(*missing);
                    continue;
                }
                _typeNumbers.emplace(type, static_cast<uint32_t>(_typesInOrder.size()));
                _typesInOrder.push_back(type);
                pending.pop_back();
            }
            return _typeNumbers.at(id);
        }

        void writeTypes()
        {
            openLine("types");
            for (auto const index: std::views::iota(std::size_t { 0 }, _typesInOrder.size()))
            {
                openLine();
                write(static_cast<uint32_t>(index));
                std::visit([&](auto const& type) { writeType(type); }, _tree.types()[_typesInOrder[index]]);
                closeLine();
            }
            closeLine();
        }

        void writeType(PrimitiveType const& type) { writeParts(type); }

        template <typename Compound>
        void writeType(Compound const& type)
        {
            open(NameOf<Compound>);
            writeParts(type);
            close();
        }

        // }}}

        static constexpr auto IndentWidth = std::size_t { 2 };

        Tree const& _tree;
        std::string _out;
        std::size_t _depth = 0;                   ///< The number of open forms that have a line of their own.
        bool _isAtLineStart = false;              ///< Whether only the indentation of the line was written.
        FloatWidth _floatWidth = FloatWidth::F64; ///< That of the node being written.
        std::unordered_map<LocalId, uint32_t> _locals; ///< The new numbers in this function or `main`.
        std::unordered_map<TypeId, uint32_t> _typeNumbers;
        std::vector<TypeId> _typesInOrder;
        std::vector<MarkId> _marks; ///< Those that were written; the position of each is its new number.
    };
} // namespace

std::string toText(Tree const& tree)
{
    return Writer { tree }.run();
}

void numberMarks(Tree& tree)
{
    // The text itself is of no use here, but so there is only one place that knows the order.
    auto writer = Writer { tree };
    std::ignore = writer.run();
    tree.reorderMarks(writer.marks());
}

} // namespace endo::typedtree
