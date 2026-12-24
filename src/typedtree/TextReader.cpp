// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <typedtree/Text.hpp>
#include <typedtree/TextCursor.hpp>
#include <typedtree/TextForms.hpp>
#include <typedtree/TextScalars.hpp>
#include <typedtree/TextTokens.hpp>
#include <typedtree/Validator.hpp>

namespace endo::typedtree
{

namespace
{
    using namespace text;

    /// How often forms with a certain name can stand in a list.
    enum class Occurrence : uint8_t
    {
        Any,
        Once,
    };

    /// A word that a form can start with, and where such forms stand.
    struct Section
    {
        std::string_view name;
        uint8_t place {}; ///< Forms with a smaller number stand first.
        Occurrence occurrence = Occurrence::Any;
    };

    constexpr auto UsesSections = std::to_array<Section>({
        { .name = "module", .place = 0 },
        { .name = NameOf<RecordDecl>, .place = 1 },
        { .name = NameOf<UnionDecl>, .place = 1 },
        { .name = NameOf<OpaqueDecl>, .place = 1 },
        { .name = NameOf<BuiltinRef>, .place = 2 },
        { .name = NameOf<ImportRef>, .place = 3 },
        { .name = NameOf<CommandExpr>, .place = 4 },
    });

    constexpr auto CommandSections = std::to_array<Section>({
        { .name = NameOf<CommandVariable>, .place = 0 },
        { .name = NameOf<CommandInput>, .place = 1, .occurrence = Occurrence::Once },
        { .name = NameOf<ExternalProgram>, .place = 2 },
        { .name = NameOf<BuiltinCommand>, .place = 2 },
    });

    constexpr auto FileSections = std::to_array<Section>({
        { .name = "types", .place = 0, .occurrence = Occurrence::Once },
        { .name = "uses", .place = 1, .occurrence = Occurrence::Once },
        { .name = NameOf<RecordDecl>, .place = 2 },
        { .name = NameOf<UnionDecl>, .place = 2 },
        { .name = NameOf<OpaqueDecl>, .place = 2 },
        { .name = NameOf<Function>, .place = 3 },
        { .name = NameOf<Value>, .place = 3 },
        { .name = "main", .place = 4, .occurrence = Occurrence::Once },
    });

    /// What the next expression inside a form is.
    enum class Place : uint8_t
    {
        Child,
        Lambda, ///< The lambda of a `rec`.
        Guard,
        ArmBody,
        VariableValue,  ///< In a `set`.
        InputText,      ///< In an `input`.
        ProgramName,    ///< In a `program`.
        Argument,       ///< In a stage, alone.
        PatternText,    ///< In a `pattern`.
        RedirectTarget, ///< In a `redirect`.
    };

    /// Where the reader is in a `command`.
    enum class CommandPlace : uint8_t
    {
        Parts,     ///< Between its variables, input and stages.
        Name,      ///< In a `program`, before its name.
        Arguments, ///< In a stage, among its arguments.
        Redirects, ///< In a stage, behind its first redirect.
    };

    /// An expression whose form was not closed yet.
    struct OpenExpr
    {
        Expr expr;
        Position position;
        Place next = Place::Child;
        Arm arm {}; ///< The arm being read.
        CommandPlace commandPlace = CommandPlace::Parts;
        Section commandPart = CommandSections.front(); ///< The part of the `command` being read.
    };

    /// A mark with the number that the text gives it.
    struct NumberedMark
    {
        uint32_t number {};
        Mark mark;
        Position position;
    };

    std::vector<Arm>* armsOf(ExprKind& kind)
    {
        if (auto* match = std::get_if<MatchExpr>(&kind))
            return &match->arms;
        if (auto* tryWith = std::get_if<TryWithExpr>(&kind))
            return &tryWith->arms;
        return nullptr;
    }

    /// Reads a tree from its tokens.
    class Reader: private Cursor
    {
      public:
        /// @param tokens All tokens of the text; the last one is End or Invalid.
        explicit Reader(std::span<Token const> tokens): Cursor { tokens }, _tree { {}, FileKind::Script } {}

        std::expected<Tree, std::vector<TextError>> run()
        {
            if (auto status = readTree(); !status)
                return std::unexpected { std::vector { std::move(status.error()) } };
            auto errors = std::vector<TextError> {};
            for (auto& [message, where]: validate(_tree))
            {
                auto const position = where ? _positions[std::to_underlying(*where)] : Position {};
                errors.push_back(
                    { .message = std::move(message), .line = position.line, .column = position.column });
            }
            if (!errors.empty())
                return std::unexpected { std::move(errors) };
            return std::move(_tree);
        }

      private:
        // {{{ helpers

        /// Names the form that an error is in, unless the text there is no token at all.
        [[nodiscard]] Status inForm(std::string_view name, Status status) const
        {
            if (isAt(TokenKind::Invalid))
                return status;
            return std::move(status).transform_error([&](TextError error) {
                error.message = std::format("{}: {}", name, error.message);
                return error;
            });
        }

        /// Checks that a form stands where forms with its name may stand.
        /// @param sections The names that are possible.
        /// @param previous The name before; replaced by the name of this form.
        /// @param expected How the message calls such a form.
        Status checkSection(std::span<Section const> sections,
                            Section& previous,
                            std::string_view expected = "a declaration") const
        {
            if (!isAt(TokenKind::Open))
                return failExpecting("'('");
            auto const& name = peek(1);
            auto const position = Position { .line = name.line, .column = name.column };
            if (name.kind == TokenKind::Invalid)
                return fail(position, name.text);
            auto const section = std::ranges::find(sections, std::string_view { name.text }, &Section::name);
            if (name.kind != TokenKind::Word || section == sections.end())
                return fail(position, std::format("expected {}, found {}", expected, describe(name)));
            if (section->place < previous.place)
                return fail(position,
                            std::format("'{}' cannot stand after '{}'", section->name, previous.name));
            if (section->name == previous.name && section->occurrence == Occurrence::Once)
                return fail(position, std::format("'{}' stands twice", section->name));
            previous = *section;
            return {};
        }

        // }}}
        // {{{ parts of forms

        /// Reads the payload of an item: the parts behind its name.
        template <typename Item>
        Status readParts(Item& item)
        {
            return readAll(FormOf<Item>.payload, item);
        }

        template <typename Parts, typename Item>
        Status readAll(Parts const& parts, Item& item)
        {
            return std::apply(
                [&](auto const&... part) {
                    return inOrder([&] {
                        return readPart(part, item);
                    }...);
                },
                parts);
        }

        template <typename Member>
        Status readPart(Plain<Member> const& part, auto& item)
        {
            return read(std::invoke(part.member, item));
        }

        template <typename Member>
        Status readPart(Binds<Member> const& part, auto& item)
        {
            return read(std::invoke(part.member, item));
        }

        template <typename Member>
        Status readPart(Digits<Member> const& part, auto& item)
        {
            if (!isAt(TokenKind::Number) || isWrittenFloat(peek().text))
                return failExpecting("an integer");
            std::invoke(part.member, item) = peek().text;
            advance();
            return {};
        }

        template <typename Member>
        Status readPart(Rest<Member> const& part, auto& item)
        {
            return readContent(std::invoke(part.member, item));
        }

        template <typename Member>
        Status readPart(Flag<Member> const& part, auto& item)
        {
            if (isAtWord(part.word))
            {
                set(std::invoke(part.member, item));
                advance();
            }
            return {};
        }

        template <typename Member>
        Status readPart(Clause<Member> const& part, auto& item)
        {
            return inOrder([&] { return open(part.name); },
                           [&] { return readContent(std::invoke(part.member, item)); },
                           [&] { return close(); });
        }

        template <typename Member>
        Status readPart(OptionalClause<Member> const& part, auto& item)
        {
            return isAtForm(part.name) ? readPart(Clause { part.name, part.member }, item) : Status {};
        }

        static void set(bool& flag) { flag = true; }

        static void set(CallPosition& position) { position = CallPosition::Tail; }

        static void set(CommandPlacement& placement) { placement = CommandPlacement::Background; }

        template <typename Item>
        Status readContent(std::vector<Item>& items)
        {
            while (!isAt(TokenKind::Close))
                if (auto status = read(items.emplace_back()); !status)
                    return status;
            return {};
        }

        template <typename Item>
        Status readContent(std::optional<Item>& item)
        {
            return read(item.emplace());
        }

        template <typename Item>
        Status readContent(Item& item)
        {
            return read(item);
        }

        // }}}
        // {{{ how things look, by their type

        Status read(uint32_t& number) { return readNumber(number, "a number"); }

        Status read(BindingId& id) { return readId(id, "the number of a binding"); }

        Status read(TryId& id) { return readId(id, "the number of a tryWith"); }

        Status read(LocalId& id) { return readId(id, "the number of a local"); }

        template <typename Id>
        Status readId(Id& id, std::string_view expected)
        {
            auto number = uint32_t { 0 };
            return readNumber(number, expected).transform([&] { id = Id { number }; });
        }

        Status read(TypeId& id)
        {
            auto const position = here();
            auto number = uint32_t { 0 };
            if (auto status = readNumber(number, "a type"); !status)
                return status;
            auto const type = _types.find(number);
            if (type == _types.end())
                return fail(position, std::format("unknown type {}", number));
            id = type->second;
            return {};
        }

        Status read(std::string& value)
        {
            if (!isAt(TokenKind::String))
                return failExpecting("a string");
            value = peek().text;
            advance();
            return {};
        }

        Status read(bool& value)
        {
            if (!isAtWord("true") && !isAtWord("false"))
                return failExpecting("'true' or 'false'");
            value = isAtWord("true");
            advance();
            return {};
        }

        /// Notes the token. The type, which decides how to round, comes later; see roundFloat().
        Status read(double& value)
        {
            auto const isNumber = isAt(TokenKind::Number) || isAt(TokenKind::Word);
            if (!isNumber || !isWrittenFloat(peek().text))
                return failExpecting("a float");
            value = 0;
            _float = &peek();
            advance();
            return {};
        }

        Status read(SourceRange& range)
        {
            constexpr auto Expected = std::string_view { "a range such as @1:1-1:5" };
            if (!isAt(TokenKind::Range))
                return failExpecting(Expected);

            struct RangePart
            {
                char before;
                uint32_t SourceRange::* number;
            };

            constexpr auto Parts = std::to_array<RangePart>({
                { .before = '@', .number = &SourceRange::line },
                { .before = ':', .number = &SourceRange::column },
                { .before = '-', .number = &SourceRange::endLine },
                { .before = ':', .number = &SourceRange::endColumn },
            });
            auto rest = std::string_view { peek().text };
            for (auto const& [before, number]: Parts)
            {
                if (!rest.starts_with(before))
                    return failExpecting(Expected);
                rest.remove_prefix(1);
                auto const error = takeNumber(rest, std::invoke(number, range));
                if (error == std::errc::result_out_of_range)
                    return fail(here(), std::format("{} is out of range", describe(peek())));
                if (error != std::errc {})
                    return failExpecting(Expected);
            }
            if (!rest.empty())
                return failExpecting(Expected);
            advance();
            return {};
        }

        template <WordEnum Enum>
        Status read(Enum& value)
        {
            return readEnum(value, TokenKind::Word);
        }

        /// Names of clauses are not words of the text form, but strings.
        Status read(ClauseKind& kind) { return readEnum(kind, TokenKind::String); }

        template <WordEnum Enum>
        Status readEnum(Enum& value, TokenKind kind)
        {
            auto const known = isAt(kind) ? enumOf<Enum>(peek().text) : std::nullopt;
            if (!known)
                return failExpecting(oneOfAll<Enum>());
            value = *known;
            advance();
            return {};
        }

        /// @return All words of an enum, for a message.
        template <WordEnum Enum>
        static std::string oneOfAll()
        {
            auto words = std::string { "one of" };
            for (auto const index: std::views::iota(std::size_t { 0 }, CountOf<Enum>))
                words += std::format("{} {}", index == 0 ? "" : ",", wordOf(static_cast<Enum>(index)));
            return words;
        }

        Status read(std::vector<std::string>& names)
        {
            return inOrder(
                [&] { return open(); }, [&] { return readContent(names); }, [&] { return close(); });
        }

        Status read(Generic& generic)
        {
            return inOrder(
                [&] { return open(); }, [&] { return readContent(generic); }, [&] { return close(); });
        }

        /// A reference where only one kind can stand is written without its name.
        Status read(TopLevelRef& reference) { return readParts(reference); }

        Status read(ImportRef& reference) { return readParts(reference); }

        Status read(BuiltinRef& reference) { return readParts(reference); }

        Status read(Target& target) { return readReference(target, "'topLevel', 'import' or 'builtin'"); }

        Status read(std::variant<LocalRef, TopLevelRef, ImportRef>& target)
        {
            return readReference(target, "'local', 'topLevel' or 'import'");
        }

        template <typename Reference>
        Status readReference(Reference& reference, std::string_view expected)
        {
            return inOrder(
                [&] { return open(); },
                [&] { return readVariant(reference, expected); },
                [&] { return std::visit([&](auto& target) { return readParts(target); }, reference); },
                [&] { return close(); });
        }

        /// Reads the word that decides which alternative of a variant follows.
        template <typename Variant>
        Status readVariant(Variant& variant, std::string_view expected)
        {
            auto known = isAt(TokenKind::Word) ? variantOf<Variant>(peek().text) : std::nullopt;
            if (!known)
                return failExpecting(expected);
            variant = *std::move(known);
            advance();
            return {};
        }

        Status read(std::optional<TryId>& target)
        {
            if (isAtWord("function"))
            {
                advance();
                return {};
            }
            if (!isAt(TokenKind::Open))
                return failExpecting("'(try' or 'function'");
            return inOrder(
                [&] { return open("try"); }, [&] { return read(target.emplace()); }, [&] { return close(); });
        }

        Status read(decltype(LiteralPattern::value)& literal)
        {
            auto const& token = peek();
            auto const isWord = token.kind == TokenKind::Word;
            if (token.kind == TokenKind::String)
                return readParts(literal.emplace<StringExpr>());
            if (isAtWord(NameOf<UnitExpr>))
            {
                literal.emplace<UnitExpr>();
                advance();
                return {};
            }
            if (isAtWord("true") || isAtWord("false"))
                return readParts(literal.emplace<BoolExpr>());
            if ((isWord || token.kind == TokenKind::Number) && isWrittenFloat(token.text))
                return readParts(literal.emplace<FloatExpr>());
            if (token.kind == TokenKind::Number)
                return readParts(literal.emplace<IntExpr>());
            return failExpecting("a literal");
        }

        Status read(Param& param) { return readItem(param); }

        Status read(LocalCleanup& entry) { return readItem(entry); }

        Status read(BindingCleanup& entry) { return readItem(entry); }

        template <typename Item>
        Status readItem(Item& item)
        {
            return inOrder([&] { return open(); }, [&] { return readParts(item); }, [&] { return close(); });
        }

        // }}}
        // {{{ expressions and patterns

        static FloatExpr* floatIn(ExprKind& kind) { return std::get_if<FloatExpr>(&kind); }

        static FloatExpr* floatIn(PatternKind& kind)
        {
            auto* const literal = std::get_if<LiteralPattern>(&kind);
            return literal ? std::get_if<FloatExpr>(&literal->value) : nullptr;
        }

        /// Gives a float its value, now that its type is known.
        Status roundFloat(FloatExpr& literal, TypeId type)
        {
            auto const* const primitive = std::get_if<PrimitiveType>(&_tree.types()[type]);
            auto const width =
                primitive && primitive->primitive == Primitive::F32 ? FloatWidth::F32 : FloatWidth::F64;
            auto const value = parseFloat(_float->text, width);
            if (value)
            {
                literal.value = *value;
                return {};
            }
            auto const position = Position { .line = _float->line, .column = _float->column };
            return fail(position,
                        value.error() == FloatError::OutOfRange
                            ? std::format("{} is out of range", describe(*_float))
                            : std::format("expected a float, found {}", describe(*_float)));
        }

        /// Reads the parts that expressions and patterns have in common.
        /// @param what What it is, for the message if the name is unknown.
        template <typename Node>
        Status readHead(Node& node, std::string_view what)
        {
            if (auto status = open(); !status)
                return status;
            if (!isAt(TokenKind::Word))
                return failExpecting(std::format("the name of a {}", what));
            auto kind = variantOf<decltype(node.kind)>(peek().text);
            if (!kind)
                return fail(here(), std::format("unknown {} {}", what, describe(peek())));
            node.kind = *std::move(kind);
            advance();
            return inForm(
                nodeInfo(node.kind).name,
                inOrder([&] { return std::visit([&](auto& parts) { return readParts(parts); }, node.kind); },
                        [&] { return read(node.type); },
                        [&] {
                            auto* const literal = floatIn(node.kind);
                            return literal ? roundFloat(*literal, node.type) : Status {};
                        },
                        [&] { return read(node.range); }));
        }

        /// Reads the start of an expression, up to its children.
        Status enterExpr(std::vector<OpenExpr>& around)
        {
            auto entered = OpenExpr { .expr = {}, .position = here() };
            auto& expr = entered.expr;
            auto status = readHead(expr, "node");
            if (!status)
                return status;
            status = inForm(nodeInfo(expr.kind).name,
                            std::visit(
                                [&]<typename Kind>(Kind& kind) {
                                    return inOrder([&] { return readAll(FormOf<Kind>.flags, kind); },
                                                   [&] { return readMarks(expr); },
                                                   [&] { return readAll(FormOf<Kind>.clauses, kind); });
                                },
                                expr.kind));
            around.push_back(std::move(entered));
            return status;
        }

        Status readMarks(Expr& expr)
        {
            if (!isAtForm("marks"))
                return {};
            return open("marks").and_then([&] {
                return readUntilClosed([&] {
                    auto mark = NumberedMark {
                        .number = 0,
                        .mark = { .kind = {}, .range = expr.range },
                        .position = here(),
                    };
                    return inOrder([&] { return open(); },
                                   [&] { return readNumber(mark.number, "the number of a mark"); },
                                   [&] { return read(mark.mark.kind); },
                                   [&] { return close(); },
                                   [&] {
                                       expr.marks.push_back(MarkId { mark.number });
                                       _marks.push_back(mark);
                                       return Status {};
                                   });
                });
            });
        }

        /// Reads what stands between the children of an expression, up to the next one.
        Status enterPlace(OpenExpr& parent)
        {
            if (auto* letRec = std::get_if<LetRecExpr>(&parent.expr.kind))
            {
                parent.next = Place::Lambda;
                return open("rec").and_then(
                    [&] { return inForm("rec", readParts(letRec->names.emplace_back())); });
            }
            auto const* const arms = armsOf(parent.expr.kind);
            if (!arms || (arms->empty() && !isAtForm("arm")))
                return {};
            parent.arm = {};
            return inOrder([&] { return open("arm"); },
                           [&] { return readPattern(parent.arm.pattern); },
                           [&] {
                               auto const hasGuard = isAtForm("guard");
                               parent.next = hasGuard ? Place::Guard : Place::ArmBody;
                               return hasGuard ? open("guard") : Status {};
                           });
        }

        /// Reads what stands between the operands of a `command`, up to the next one or to its end.
        Status enterCommandPlace(OpenExpr& parent, CommandExpr& command)
        {
            while (parent.next == Place::Child)
            {
                auto const isAtEnd = isAt(TokenKind::Close);
                if (parent.commandPlace == CommandPlace::Parts)
                {
                    if (isAtEnd)
                        return {};
                    if (auto status = inForm(NameOf<CommandExpr>, openCommandPart(parent, command)); !status)
                        return status;
                }
                else if (parent.commandPlace == CommandPlace::Name)
                {
                    if (isAtEnd)
                        return inForm(parent.commandPart.name, failExpecting("the name of the program"));
                    parent.next = Place::ProgramName;
                    parent.commandPlace = CommandPlace::Arguments;
                }
                else if (isAtEnd)
                {
                    advance();
                    parent.commandPlace = CommandPlace::Parts;
                }
                else if (auto status =
                             inForm(parent.commandPart.name, openStagePart(parent, command.stages.back()));
                         !status)
                {
                    return status;
                }
            }
            return {};
        }

        /// Reads the start of a `set`, an `input` or a stage.
        Status openCommandPart(OpenExpr& parent, CommandExpr& command)
        {
            if (auto status = checkSection(CommandSections, parent.commandPart, "a part of a command");
                !status)
                return status;
            if (parent.commandPart.name == NameOf<CommandVariable>)
            {
                parent.next = Place::VariableValue;
                return open(NameOf<CommandVariable>).and_then([&] {
                    return readParts(command.variables.emplace_back());
                });
            }
            if (parent.commandPart.name == NameOf<CommandInput>)
            {
                parent.next = Place::InputText;
                return open(NameOf<CommandInput>).and_then([&] {
                    return readParts(command.input.emplace());
                });
            }
            auto& stage = command.stages.emplace_back();
            return inOrder(
                [&] { return open(); },
                [&] { return readVariant(stage.runs, "'program' or 'builtinCommand'"); },
                [&] { return std::visit([&](auto& runs) { return readParts(runs); }, stage.runs); },
                [&] { return readParts(stage); },
                [&] {
                    parent.commandPlace = std::holds_alternative<ExternalProgram>(stage.runs)
                                              ? CommandPlace::Name
                                              : CommandPlace::Arguments;
                    return Status {};
                });
        }

        /// Reads the start of an argument or redirect. One without an expression is read to its end.
        Status openStagePart(OpenExpr& parent, CommandStage& stage)
        {
            if (isAtForm(NameOf<Redirect>))
            {
                parent.commandPlace = CommandPlace::Redirects;
                return inOrder([&] { return open(NameOf<Redirect>); },
                               [&] { return readParts(stage.redirects.emplace_back()); },
                               [&] {
                                   if (isAt(TokenKind::Close))
                                       return close();
                                   parent.next = Place::RedirectTarget;
                                   return Status {};
                               });
            }
            if (parent.commandPlace == CommandPlace::Redirects)
                return isAt(TokenKind::Open) ? fail(here(), "an argument cannot stand after a redirect")
                                             : failExpecting("')'");
            if (!isAtForm(NameOf<CommandPattern>))
            {
                parent.next = Place::Argument;
                return {};
            }
            parent.next = Place::PatternText;
            return open(NameOf<CommandPattern>).and_then([&] {
                return readParts(stage.arguments.emplace_back().pattern.emplace());
            });
        }

        /// Gives an expression to the part of a `command` that it stands in.
        Status leaveOperand(CommandExpr& command, Place place, ExprId operand)
        {
            switch (place)
            {
                case Place::VariableValue: command.variables.back().value = operand; return close();
                case Place::InputText: command.input->text = operand; return close();
                case Place::ProgramName:
                    command.stages.back().runs = ExternalProgram { .name = operand };
                    return {};
                case Place::Argument:
                    command.stages.back().arguments.push_back({ .value = operand, .pattern = {} });
                    return {};
                case Place::PatternText:
                    command.stages.back().arguments.back().value = operand;
                    return close();
                case Place::RedirectTarget:
                    command.stages.back().redirects.back().target = operand;
                    return close();
                case Place::Child:
                case Place::Lambda:
                case Place::Guard:
                case Place::ArmBody: break;
            }
            return {};
        }

        /// Gives an expression to the one around it.
        Status leaveChild(OpenExpr& parent, ExprId child)
        {
            if (auto* command = std::get_if<CommandExpr>(&parent.expr.kind))
                return leaveOperand(*command, std::exchange(parent.next, Place::Child), child);
            switch (std::exchange(parent.next, Place::Child))
            {
                case Place::Child: parent.expr.children.push_back(child); return {};
                case Place::Lambda: parent.expr.children.push_back(child); return close();
                case Place::Guard:
                    parent.arm.guard = child;
                    parent.next = Place::ArmBody;
                    return close();
                case Place::ArmBody:
                    parent.arm.body = child;
                    armsOf(parent.expr.kind)->push_back(parent.arm);
                    return close();
                case Place::VariableValue:
                case Place::InputText:
                case Place::ProgramName:
                case Place::Argument:
                case Place::PatternText:
                case Place::RedirectTarget: break;
            }
            return {};
        }

        /// Reads an expression and everything in it. Does not recurse, since the stack may be small.
        Status readExpr(ExprId& result)
        {
            auto open = std::vector<OpenExpr> {};
            if (auto status = enterExpr(open); !status)
                return status;
            while (true)
            {
                auto& current = open.back();
                if (auto* command = std::get_if<CommandExpr>(&current.expr.kind))
                    if (auto status = enterCommandPlace(current, *command); !status)
                        return status;
                if (current.next != Place::Child || !isAt(TokenKind::Close))
                {
                    auto status = current.next == Place::Child ? enterPlace(current) : Status {};
                    if (status)
                        status = enterExpr(open);
                    if (!status)
                        return status;
                    continue;
                }
                advance();
                auto const id = _tree.addExpr(std::move(current.expr));
                _positions.push_back(current.position);
                open.pop_back();
                if (open.empty())
                {
                    result = id;
                    return {};
                }
                if (auto status = leaveChild(open.back(), id); !status)
                    return status;
            }
        }

        /// Reads a pattern and everything in it, without recursion.
        Status readPattern(PatternId& result)
        {
            auto open = std::vector<Pattern> {};
            while (true)
            {
                if (open.empty() || !isAt(TokenKind::Close))
                {
                    if (auto status = readHead(open.emplace_back(), "pattern"); !status)
                        return status;
                    continue;
                }
                advance();
                auto const id = _tree.addPattern(std::move(open.back()));
                open.pop_back();
                if (open.empty())
                {
                    result = id;
                    return {};
                }
                open.back().children.push_back(id);
            }
        }

        // }}}
        // {{{ sections

        Status readTree()
        {
            auto name = std::string {};
            auto kind = FileKind {};
            auto version = uint32_t { 0 };
            auto session = std::string {};
            auto module = std::string {};
            return inOrder(
                [&] { return open("tree"); },
                [&] { return readVersion(version); },
                [&] { return read(name); },
                [&] { return readKind(version, kind); },
                [&] { return version == SessionVersion ? readSessionName(session) : Status {}; },
                [&] {
                    return kind == FileKind::Module && isAt(TokenKind::String) ? read(module) : Status {};
                },
                [&] {
                    _tree = Tree { std::move(name), kind, std::move(session), std::move(module) };
                    return open("types");
                },
                [&] { return readUntilClosed([&] { return readTypeEntry(); }); },
                [&] { return open("uses"); },
                [&] { return readUses(); },
                [&] { return readDeclarations(); },
                [&] { return readMain(); },
                [&] { return close(); },
                [&] { return isAt(TokenKind::End) ? Status {} : failExpecting("the end of the text"); },
                [&] { return addMarks(); });
        }

        Status readVersion(uint32_t& version)
        {
            auto const position = here();
            return readNumber(version, "the version").and_then([&] -> Status {
                if (version != Version && version != SessionVersion)
                    return fail(position, std::format("unsupported version {}", version));
                return {};
            });
        }

        Status readKind(uint32_t version, FileKind& kind)
        {
            auto const position = here();
            return read(kind).and_then([&] -> Status {
                auto const expected = kind == FileKind::Session ? SessionVersion : Version;
                if (version != expected)
                    return fail(position, std::format("a {} has version {}", wordOf(kind), expected));
                return {};
            });
        }

        Status readSessionName(std::string& name)
        {
            auto const position = here();
            return read(name).and_then([&] -> Status {
                if (!isSessionName(name))
                    return fail(position, "the name of a session has to start with 'session:'");
                return {};
            });
        }

        Status readTypeEntry()
        {
            auto const position = here();
            auto number = uint32_t { 0 };
            auto type = Type {};
            return inOrder([&] { return open(); },
                           [&] { return readNumber(number, "the number of the type"); },
                           [&] -> Status {
                               if (_types.contains(number))
                                   return fail(position, std::format("type {} is defined twice", number));
                               return readType(type);
                           },
                           [&] { return close(); },
                           [&] -> Status {
                               auto const count = _tree.types().size();
                               auto const id = _tree.types().intern(std::move(type));
                               _types.emplace(number, id);
                               if (_tree.types().size() == count)
                                   return fail(position,
                                               std::format("type {} is the same as another type", number));
                               return {};
                           });
        }

        Status readType(Type& type)
        {
            constexpr auto Expected = std::string_view { "a type" };
            if (isAt(TokenKind::Word))
            {
                if (!enumOf<Primitive>(peek().text))
                    return fail(here(), std::format("unknown type {}", describe(peek())));
                return readParts(type.emplace<PrimitiveType>());
            }
            return inOrder([&] { return take(TokenKind::Open, Expected); },
                           [&] { return readVariant(type, "the name of a type"); },
                           [&] {
                               return std::visit(
                                   [&]<typename Compound>(Compound& compound) {
                                       return inForm(NameOf<Compound>, readParts(compound));
                                   },
                                   type);
                           },
                           [&] { return close(); });
        }

        Status readUses()
        {
            auto previous = UsesSections.front();
            return readUntilClosed([&] -> Status {
                if (auto status = checkSection(UsesSections, previous); !status)
                    return status;
                if (previous.name == UsesSections.front().name)
                    return readUsedName(previous.name).transform([&](std::string name) {
                        _tree.useModule(std::move(name));
                    });
                if (previous.name == NameOf<CommandExpr>)
                    return readUsedName(previous.name).transform([&](std::string name) {
                        _tree.useCommand(std::move(name));
                    });
                if (variantOf<decltype(TypeDecl::definition)>(previous.name))
                    return readTypeDecl().transform([&] { _tree.useType(std::move(_typeDecl)); });
                return readUsedFunction();
            });
        }

        /// Reads an entry of `uses` that has only a name.
        std::expected<std::string, TextError> readUsedName(std::string_view form)
        {
            auto name = std::string {};
            return inOrder([&] { return open(form); },
                           [&] { return inForm(form, read(name)); },
                           [&] { return close(); })
                .transform([&] { return std::move(name); });
        }

        Status readUsedFunction()
        {
            auto used = UsedFunction {};
            return inOrder([&] { return open(); },
                           [&] { return readVariant(used.target, "'builtin' or 'import'"); },
                           [&] {
                               return std::visit(
                                   [&]<typename Reference>(Reference& target) {
                                       return inForm(NameOf<Reference>,
                                                     inOrder([&] { return readParts(target); },
                                                             [&] { return readParts(used); }));
                                   },
                                   used.target);
                           },
                           [&] { return close(); })
                .transform([&] { _tree.useFunction(std::move(used)); });
        }

        /// Reads the declarations and stops before `main`.
        Status readDeclarations()
        {
            auto previous = Section { .name = "uses", .place = 1, .occurrence = Occurrence::Once };
            while (true)
            {
                if (auto status = checkSection(FileSections, previous); !status)
                    return status;
                if (previous.name == FileSections.back().name)
                    return {};
                auto status = Status {};
                if (previous.name == NameOf<Function>)
                    status = readFunction();
                else if (previous.name == NameOf<Value>)
                    status = readValue();
                else
                    status = readTypeDecl().transform([&] { _tree.addTypeDecl(std::move(_typeDecl)); });
                if (!status)
                    return status;
            }
        }

        /// Reads the declaration of a type into `_typeDecl`.
        Status readTypeDecl()
        {
            _typeDecl = {};
            return inOrder([&] { return open(); },
                           [&] { return readVariant(_typeDecl.definition, "'record', 'union' or 'opaque'"); },
                           [&] {
                               return std::visit(
                                   [&]<typename Parts>(Parts& parts) {
                                       return inForm(NameOf<Parts>,
                                                     inOrder([&] { return readParts(_typeDecl); },
                                                             [&] { return readMembers(parts); }));
                                   },
                                   _typeDecl.definition);
                           });
        }

        Status readMembers(OpaqueDecl& /*opaque*/) { return close(); }

        Status readMembers(RecordDecl& record) { return readFields(record.fields); }

        Status readMembers(UnionDecl& alternatives)
        {
            return readUntilClosed([&] {
                auto& alternative = alternatives.cases.emplace_back();
                return inOrder([&] { return open("case"); },
                               [&] { return readParts(alternative); },
                               [&] { return readFields(alternative.fields); });
            });
        }

        /// Reads fields and the end of the form around them.
        Status readFields(std::vector<Field>& fields)
        {
            return readUntilClosed([&] {
                return inOrder([&] { return open("field"); },
                               [&] { return readParts(fields.emplace_back()); },
                               [&] { return close(); });
            });
        }

        Status readValue()
        {
            auto value = NumberedBinding<Value, Binding> {};
            return readNumbered(value).and_then([&] { return close(); }).transform([&] {
                _tree.addBinding(std::move(value.binding));
            });
        }

        Status readFunction()
        {
            auto const position = here();
            auto function = NumberedBinding<Function, Binding> {};
            auto& definition = function.binding.definition.emplace<Function>();
            return inOrder([&] { return readNumbered(function); },
                           [&] -> Status {
                               if (function.arity != definition.params.size())
                                   return fail(
                                       position,
                                       std::format("function: arity {}, but the number of params is {}",
                                                   function.arity,
                                                   definition.params.size()));
                               return readExpr(definition.body);
                           },
                           [&] { return close(); })
                .transform([&] { _tree.addBinding(std::move(function.binding)); });
        }

        /// Reads what stands before the body, and checks the number.
        template <typename Definition>
        Status readNumbered(NumberedBinding<Definition, Binding>& numbered)
        {
            auto const position = here();
            auto const expected = _tree.nextBindingId();
            return inOrder([&] { return open(NameOf<Definition>); },
                           [&] { return inForm(NameOf<Definition>, readParts(numbered)); },
                           [&] -> Status {
                               if (numbered.number == expected)
                                   return {};
                               return fail(position,
                                           std::format("{}: has the number {}, expected {}",
                                                       NameOf<Definition>,
                                                       std::to_underlying(numbered.number),
                                                       std::to_underlying(expected)));
                           });
        }

        Status readMain()
        {
            auto main = Main {};
            return inOrder([&] { return open("main"); },
                           [&] { return inForm("main", readParts(main)); },
                           [&] {
                               return readUntilClosed(
                                   [&] { return readExpr(main.statements.emplace_back()); });
                           })
                .transform([&] { _tree.setMain(std::move(main)); });
        }

        /// Adds the marks, now that all are known. In a tree the number of a mark is its position.
        Status addMarks()
        {
            auto seen = std::unordered_set<uint32_t> {};
            for (auto const& mark: _marks)
            {
                if (!seen.insert(mark.number).second)
                    return fail(mark.position,
                                std::format("the number of mark {} is used twice", mark.number));
                if (mark.number >= _marks.size())
                    return fail(mark.position,
                                std::format("mark {} has a number that is too high, the tree has {} in all",
                                            mark.number,
                                            _marks.size()));
            }
            std::ranges::sort(_marks, {}, &NumberedMark::number);
            for (auto const& mark: _marks)
                _tree.addMark(mark.mark);
            return {};
        }

        // }}}

        Tree _tree;
        std::unordered_map<uint32_t, TypeId> _types; ///< The types by their numbers in the text.
        std::vector<Position> _positions;            ///< Where each expression starts, by its id.
        std::vector<NumberedMark> _marks;
        Token const* _float = nullptr; ///< The float read last.
        TypeDecl _typeDecl;            ///< The declaration read last.
    };
} // namespace

std::expected<Tree, std::vector<TextError>> fromText(std::string_view text)
{
    return tokenize(text)
        .transform_error([](TextError error) { return std::vector { std::move(error) }; })
        .and_then([](std::vector<Token> const& tokens) { return Reader { tokens }.run(); });
}

} // namespace endo::typedtree
