// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <unordered_set>
#include <utility>

#include "ValidatorParts.hpp"

namespace endo::typedtree::validation
{

namespace
{
    /// The type of a `command`.
    struct CommandType
    {
        CommandMode mode {};
        Primitive ok {};           ///< The type in its `Ok`.
        std::string_view expected; ///< The whole type, for the message.
    };

    constexpr auto CommandTypes = std::to_array<CommandType>({
        { .mode = CommandMode::Print, .ok = Primitive::Unit, .expected = "(result unit Error)" },
        { .mode = CommandMode::Capture, .ok = Primitive::Str, .expected = "(result str Error)" },
    });

    /// @return Whether a variable of a `command` can have this name: `[A-Za-z_][A-Za-z0-9_]*`.
    bool isVariableName(std::string_view name)
    {
        auto const isDigit = [](char c) {
            return c >= '0' && c <= '9';
        };
        auto const isAllowed = [&](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || isDigit(c);
        };
        return !name.empty() && !isDigit(name.front()) && std::ranges::all_of(name, isAllowed);
    }

    /// Checks one expression. There is one overload for each kind that has rules of its own.
    class NodeChecker
    {
      public:
        NodeChecker(Facts& facts, ExprId id, std::span<Generic const> generics):
            _facts { facts },
            _id { id },
            _expr { facts.tree().expr(id) },
            _name { nodeInfo(_expr.kind).name },
            _generics { generics }
        {
        }

        void check()
        {
            for (auto const type: typesMentionedBy(_expr))
                checkMentionedType(_facts, type, _name, _generics, _id);
            checkMarks();
            std::visit(*this, _expr.kind);
        }

        void operator()(IntExpr const& node) { _facts.checkLiteral(node, _expr.type, _name, _id); }

        void operator()(FloatExpr const& node) { _facts.checkLiteral(node, _expr.type, _name, _id); }

        void operator()(StringExpr const& /*node*/) { expectOwn(Primitive::Str); }

        void operator()(BoolExpr const& /*node*/) { expectOwn(Primitive::Bool); }

        void operator()(UnitExpr const& /*node*/) { expectOwn(Primitive::Unit); }

        // The type of a local, of `break` and `continue`, and of the value of `yield`, `exitWith` and an
        // assignment to a local depend on where the expression stands; checkBodies() looks at them.
        void operator()(LocalExpr const& /*node*/) {}

        void operator()(BreakExpr const& /*node*/) {}

        void operator()(ContinueExpr const& /*node*/) {}

        void operator()(ExitWithExpr const& /*node*/) {}

        void operator()(UnreachableExpr const& /*node*/) {}

        void operator()(YieldExpr const& /*node*/) { expectOwn(Primitive::Unit); }

        void operator()(YieldAllExpr const& /*node*/) { expectOwn(Primitive::Unit); }

        void operator()(TopLevelExpr const& node) { checkValue(node.target, node.typeArguments); }

        void operator()(ImportExpr const& node) { checkValue(node.target, node.typeArguments); }

        void operator()(BuiltinExpr const& node) { checkValue(node.target, node.typeArguments); }

        void operator()(CallDirectExpr const& node)
        {
            auto const definition = resolve(node.target, node.typeArguments);
            if (!definition)
                return;
            if (definition->arity == 0)
            {
                report(std::format("'{}' is not a function", _facts.describe(node.target)));
                return;
            }
            if (definition->arity != _expr.children.size())
            {
                report(std::format("'{}' expects {}, got {}",
                                   _facts.describe(node.target),
                                   counted(definition->arity, "argument", "arguments"),
                                   _expr.children.size()));
                return;
            }
            checkArguments(definition->type, node.typeArguments);
        }

        void operator()(PartialExpr const& node)
        {
            auto const definition = resolve(node.target, node.typeArguments);
            if (!definition)
                return;
            if (!definition->callMarks.empty())
            {
                reportMarkedValue(node.target);
                return;
            }
            if (_expr.children.size() >= definition->arity)
            {
                report(std::format("a partial call of '{}' takes less than {}, got {}",
                                   _facts.describe(node.target),
                                   counted(definition->arity, "argument", "arguments"),
                                   _expr.children.size()));
                return;
            }
            checkArguments(definition->type, node.typeArguments);
        }

        void operator()(CallIndirectExpr const& /*node*/)
        {
            auto const signature =
                _facts.requireSignature(childType(0), _expr.children.size() - 1, childName(0), _id);
            if (!signature)
                return;
            for (auto const index: std::views::iota(std::size_t { 0 }, signature->parameters.size()))
                expectChild(index + 1, signature->parameters[index]);
            expectOwn(signature->result);
        }

        void operator()(LambdaExpr const& node)
        {
            if (node.params.empty())
            {
                report("lambda has no parameters");
                return;
            }
            if (repeatsAClause(node.notChecked))
                report("lambda lists a clause twice in notChecked");
            auto const signature = _facts.requireSignature(_expr.type, node.params.size(), _name, _id);
            if (!signature)
                return;
            for (auto const index: std::views::iota(std::size_t { 0 }, node.params.size()))
                _facts.expectType(node.params[index].type,
                                  { .type = signature->parameters[index], .arguments = {} },
                                  std::format("parameter {} of lambda", index + 1),
                                  _id);
            expectChild(0, signature->result);
        }

        void operator()(LetRecExpr const& /*node*/)
        {
            expectOwn(Primitive::Unit);
            for (auto const index: indices())
                if (!std::holds_alternative<LambdaExpr>(child(index).kind))
                    report(std::format("{} is not a lambda", childName(index)));
        }

        void operator()(ArithExpr const& /*node*/)
        {
            if (checkSameOperands() && requireNumber(_expr.type, _name))
                expectOwn(childType(0));
        }

        void operator()(NegateExpr const& /*node*/)
        {
            if (requireNumber(_expr.type, _name))
                expectChild(0, _expr.type);
        }

        void operator()(CompareExpr const& node)
        {
            expectOwn(Primitive::Bool);
            auto const isEquality = node.op == CompareOp::Eq || node.op == CompareOp::Ne;
            if (checkSameOperands())
                _facts.requireConstraint(
                    childType(0), isEquality ? Constraint::Comparable : Constraint::Ordered, _generics, _id);
        }

        void operator()(AndExpr const& /*node*/) { checkLogic(); }

        void operator()(OrExpr const& /*node*/) { checkLogic(); }

        void operator()(NotExpr const& /*node*/) { checkLogic(); }

        void operator()(ConvertExpr const& /*node*/)
        {
            requireNumber(_expr.type, _name);
            requireNumber(childType(0), childName(0));
        }

        void operator()(IndexExpr const& /*node*/)
        {
            if (auto const* list = requireChild<ListType>(0, "a list"))
                expectOwn(list->element);
            expectChild(1, Primitive::I64);
        }

        void operator()(BlockExpr const& /*node*/)
        {
            auto const last = _expr.children.size() - 1;
            for (auto const index: std::views::iota(std::size_t { 0 }, last))
                expectChild(index, Primitive::Unit);
            expectChild(last, _expr.type);
        }

        void operator()(LetExpr const& /*node*/) { expectOwn(Primitive::Unit); }

        void operator()(InitTopLevelExpr const& node)
        {
            expectOwn(Primitive::Unit);
            auto const definition = _facts.resolve(TopLevelRef { node.binding }, _id);
            if (!definition)
                return;
            if (definition->arity != 0)
            {
                report(std::format("'{}' is a function and cannot be initialised",
                                   _facts.tree().binding(node.binding).name));
                return;
            }
            expectChild(0, definition->type);
        }

        void operator()(AssignExpr const& node)
        {
            expectOwn(Primitive::Unit);
            // A local is checked where its scope is known.
            if (std::holds_alternative<LocalRef>(node.target))
                return;
            auto const* const topLevel = std::get_if<TopLevelRef>(&node.target);
            auto const target =
                topLevel != nullptr ? Target { *topLevel } : Target { std::get<ImportRef>(node.target) };
            auto const definition = _facts.resolve(target, _id);
            if (!definition)
                return;
            auto const& tree = _facts.tree();
            if (!(topLevel != nullptr ? tree.binding(topLevel->binding).isMutable
                                      : tree.findUsedFunction(target)->isMutable))
            {
                report(std::format("'{}' is not mutable", _facts.describe(target)));
                return;
            }
            expectChild(0, definition->type);
        }

        void operator()(NewRefExpr const& /*node*/)
        {
            if (auto const* reference = requireOwn<RefType>("a ref"))
                expectChild(0, reference->value);
        }

        void operator()(ReadRefExpr const& /*node*/)
        {
            if (auto const* reference = requireChild<RefType>(0, "a ref"))
                expectOwn(reference->value);
        }

        void operator()(WriteRefExpr const& /*node*/)
        {
            expectOwn(Primitive::Unit);
            if (auto const* reference = requireChild<RefType>(0, "a ref"))
                expectChild(1, reference->value);
        }

        void operator()(IfExpr const& /*node*/)
        {
            expectChild(0, Primitive::Bool);
            if (childType(1) != childType(2))
            {
                report(std::format("branches have different types: {} and {}",
                                   _facts.describe(childType(1)),
                                   _facts.describe(childType(2))));
                return;
            }
            expectOwn(childType(1));
        }

        void operator()(MatchExpr const& node) { checkArms(node.arms); }

        void operator()(WhileExpr const& /*node*/)
        {
            expectChild(0, Primitive::Bool);
            checkLoop();
        }

        void operator()(ForListExpr const& /*node*/)
        {
            requireChild<ListType>(0, "a list");
            checkLoop();
        }

        void operator()(ForSeqExpr const& /*node*/)
        {
            requireChild<SeqType>(0, "a seq");
            checkLoop();
        }

        void operator()(ForRangeExpr const& /*node*/)
        {
            auto const kind = _facts.numberClass(childType(0));
            if (kind != NumberClass::Signed && kind != NumberClass::Unsigned)
                _facts.reportKind(childType(0), "an integer type", childName(0), _id);
            expectChild(1, childType(0));
            expectChild(2, childType(0));
            checkLoop();
        }

        void operator()(TupleExpr const& /*node*/)
        {
            auto const* const tuple = requireOwn<TupleType>("a tuple");
            if (tuple && expectCount(tuple->elements.size()))
                for (auto const index: indices())
                    expectChild(index, tuple->elements[index]);
        }

        void operator()(ListExpr const& /*node*/)
        {
            if (auto const* list = requireOwn<ListType>("a list"))
                for (auto const index: indices())
                    expectChild(index, list->element);
        }

        void operator()(RecordExpr const& node)
        {
            auto const declared = _facts.recordFields(_expr.type);
            if (!declared)
            {
                reportOwn("a record");
                return;
            }
            checkSource();
            checkFields(node.fields, 0);
            auto const named = std::unordered_set<std::string_view>(node.fields.begin(), node.fields.end());
            for (auto const& field: declared->fields)
                if (!named.contains(field.name))
                    report(std::format("field '{}' has no value", field.name));
        }

        void operator()(UpdateRecordExpr const& node)
        {
            if (!_facts.recordFields(_expr.type))
            {
                reportOwn("a record");
                return;
            }
            checkSource();
            expectChild(0, _expr.type);
            checkFields(node.fields, 1);
        }

        void operator()(CaseExpr const& node)
        {
            auto const* const list = _facts.as<ListType>(_expr.type);
            auto const fields =
                list && node.name == "::"
                    ? std::optional { FieldsOf { .fields = { { .name = "", .type = list->element },
                                                             { .name = "", .type = _expr.type }, },
                                                 .arguments = std::nullopt, } }
                    : _facts.caseFields(_expr.type, node.name);
            if (!fields)
            {
                report(std::format("type {} has no case '{}'", _facts.describe(_expr.type), node.name));
                return;
            }
            if (expectCount(fields->fields.size()))
                for (auto const index: indices())
                    expectChild(index,
                                { .type = fields->fields[index].type, .arguments = fields->arguments });
        }

        void operator()(FieldExpr const& node)
        {
            if (auto const type = _facts.fieldType(childType(0), node.name))
                _facts.expectType(_expr.type, *type, _name, _id);
            else
                report(std::format("type {} has no field '{}'", _facts.describe(childType(0)), node.name));
        }

        void operator()(LazyExpr const& /*node*/)
        {
            if (auto const* lazy = requireOwn<LazyType>("a lazy"))
                expectChild(0, lazy->value);
        }

        void operator()(SeqExpr const& /*node*/)
        {
            requireOwn<SeqType>("a seq");
            expectChild(0, Primitive::Unit);
        }

        void operator()(TryWithExpr const& node)
        {
            if (!_facts.as<OptionType>(node.catches) && !_facts.as<ResultType>(node.catches))
                report(std::format("tryWith catches {}, expected an option or a result",
                                   _facts.describe(node.catches)));
            expectChild(0, _expr.type);
            checkArms(node.arms);
        }

        void operator()(TryFinallyExpr const& /*node*/)
        {
            expectChild(0, _expr.type);
            expectChild(1, Primitive::Unit);
        }

        void operator()(CommandExpr const& node)
        {
            checkCommandType(node.mode);
            if (node.placement == CommandPlacement::Background && node.mode != CommandMode::Print)
                report("a command in the background captures its output");
            checkVariables(node.variables);
            if (node.input)
                expectText(node.input->text, "the child of input");
            for (auto const& stage: node.stages)
                checkStage(stage);
        }

      private:
        /// Checks that an operand of a `command` is a `str`.
        void expectText(ExprId operand, std::string_view name)
        {
            _facts.expectType(_facts.tree().expr(operand).type, Primitive::Str, name, _id);
        }

        void checkCommandType(CommandMode mode)
        {
            auto const types = std::span { CommandTypes };
            auto const expected = std::ranges::find(types, mode, &CommandType::mode);
            auto const* const result = _facts.as<ResultType>(_expr.type);
            if (expected != types.end()
                && (!result || _facts.primitive(result->ok) != expected->ok
                    || !_facts.isBuiltinError(result->error)))
                reportOwn(expected->expected);
        }

        void checkVariables(std::span<CommandVariable const> variables)
        {
            auto seen = std::unordered_set<std::string_view> {};
            for (auto const& variable: variables)
            {
                if (!isVariableName(variable.name))
                    report(std::format("'{}' cannot be the name of a variable", variable.name));
                if (!seen.insert(variable.name).second)
                    report(std::format("command sets '{}' twice", variable.name));
                expectText(variable.value, "the child of set");
            }
        }

        void checkStage(CommandStage const& stage)
        {
            if (auto const* program = std::get_if<ExternalProgram>(&stage.runs))
                expectText(program->name, "the name of a program");
            else if (auto const& name = std::get<BuiltinCommand>(stage.runs).name;
                     !std::ranges::contains(_facts.tree().usedCommands(), name))
                report(std::format("command '{}' is not listed in uses", name));
            for (auto const& argument: stage.arguments)
                checkArgument(argument);
            for (auto const& redirect: stage.redirects)
                checkRedirect(redirect);
        }

        void checkArgument(CommandArgument const& argument)
        {
            if (argument.pattern)
            {
                expectText(argument.value, "the child of pattern");
                return;
            }
            auto const type = _facts.tree().expr(argument.value).type;
            auto const* const list = _facts.as<ListType>(type);
            if (_facts.primitive(list ? list->element : type) != Primitive::Str)
                _facts.reportKind(type, "str or (list str)", "an argument of command", _id);
        }

        void checkRedirect(Redirect const& redirect)
        {
            if (redirect.kind == RedirectKind::OutputToErrors && _facts.tree().kind() != FileKind::Session)
                report("redirect outputToErrors stands outside a session");
            if (redirect.target.has_value() != hasTarget(redirect.kind))
                report(hasTarget(redirect.kind)
                           ? "redirect has no child, expected 1"
                           : std::format("redirect {} has a child, expected none",
                                         redirect.kind == RedirectKind::ErrorsToOutput ? "errorsToOutput"
                                                                                       : "outputToErrors"));
            if (redirect.target)
                expectText(*redirect.target, "the child of redirect");
        }

        void report(std::string message) { _facts.report(_id, std::move(message)); }

        [[nodiscard]] Expr const& child(std::size_t index) const
        {
            return _facts.tree().expr(_expr.children[index]);
        }

        [[nodiscard]] TypeId childType(std::size_t index) const { return child(index).type; }

        [[nodiscard]] std::string childName(std::size_t index) const
        {
            return std::format("child {} of {}", index + 1, _name);
        }

        [[nodiscard]] std::ranges::iota_view<std::size_t, std::size_t> indices() const
        {
            return std::views::iota(std::size_t { 0 }, _expr.children.size());
        }

        void expectChild(std::size_t index, Instance const& expected)
        {
            _facts.expectType(childType(index), expected, childName(index), _id);
        }

        void expectChild(std::size_t index, TypeId expected)
        {
            expectChild(index, Instance { .type = expected, .arguments = std::nullopt });
        }

        void expectChild(std::size_t index, Primitive expected)
        {
            _facts.expectType(childType(index), expected, childName(index), _id);
        }

        void expectOwn(TypeId expected)
        {
            _facts.expectType(_expr.type, { .type = expected, .arguments = {} }, _name, _id);
        }

        void expectOwn(Primitive expected) { _facts.expectType(_expr.type, expected, _name, _id); }

        void reportOwn(std::string_view expected) { _facts.reportKind(_expr.type, expected, _name, _id); }

        /// Reports a number of children that does not fit the type.
        /// @return Whether it fits.
        bool expectCount(std::size_t expected)
        {
            if (_expr.children.size() != expected)
                report(std::format("{} has {}, expected {}",
                                   _name,
                                   counted(_expr.children.size(), "child", "children"),
                                   expected));
            return _expr.children.size() == expected;
        }

        /// @return The parts of the node's type; null, with an error, if it is of another kind.
        template <typename Kind>
        Kind const* requireOwn(std::string_view expected)
        {
            auto const* const type = _facts.as<Kind>(_expr.type);
            if (!type)
                reportOwn(expected);
            return type;
        }

        /// @return The parts of a child's type; null, with an error, if it is of another kind.
        template <typename Kind>
        Kind const* requireChild(std::size_t index, std::string_view expected)
        {
            auto const* const type = _facts.as<Kind>(childType(index));
            if (!type)
                _facts.reportKind(childType(index), expected, childName(index), _id);
            return type;
        }

        /// @return Whether the type is a number type; reports it otherwise.
        bool requireNumber(TypeId type, std::string_view name)
        {
            auto const isNumber = _facts.numberClass(type) != NumberClass::None;
            if (!isNumber)
                _facts.reportKind(type, "a number type", name, _id);
            return isNumber;
        }

        /// @return Whether both operands have one type; reports it otherwise.
        bool checkSameOperands()
        {
            auto const isSame = childType(0) == childType(1);
            if (!isSame)
                report(std::format("operands have different types: {} and {}",
                                   _facts.describe(childType(0)),
                                   _facts.describe(childType(1))));
            return isSame;
        }

        void checkLogic()
        {
            expectOwn(Primitive::Bool);
            for (auto const index: indices())
                expectChild(index, Primitive::Bool);
        }

        /// Checks what all loops have in common. The body is the last child.
        void checkLoop()
        {
            expectOwn(Primitive::Unit);
            expectChild(_expr.children.size() - 1, Primitive::Unit);
        }

        void checkArms(std::span<Arm const> arms)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, arms.size()))
            {
                auto const& arm = arms[index];
                auto const nameOf = [&](std::string_view part) {
                    return std::format("the {} of arm {} of {}", part, index + 1, _name);
                };
                if (arm.guard)
                    _facts.expectType(
                        _facts.tree().expr(*arm.guard).type, Primitive::Bool, nameOf("guard"), _id);
                _facts.expectType(_facts.tree().expr(arm.body).type,
                                  { .type = _expr.type, .arguments = {} },
                                  nameOf("body"),
                                  _id);
            }
        }

        /// Reports a record that the tree makes although only built-ins can.
        void checkSource()
        {
            auto const* const named = _facts.as<NamedType>(_expr.type);
            auto const* const known = named ? findBuiltinRecord(named->module, named->name) : nullptr;
            if (known && known->source == RecordSource::OnlyBuiltins)
                report(std::format("{} makes a {}, which only built-ins can do", _name, known->name));
        }

        /// Checks the values given for named fields, which start at a certain child.
        void checkFields(std::span<std::string const> names, std::size_t firstChild)
        {
            auto const types = _facts.fieldTypes(_expr.type, names, _id);
            for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
                if (types[index])
                    expectChild(firstChild + index, *types[index]);
        }

        /// Finds what the node refers to and checks its type arguments.
        std::optional<Definition> resolve(Target const& target, std::span<TypeId const> typeArguments)
        {
            auto const definition = _facts.resolve(target, _id);
            if (!definition)
                return std::nullopt;
            auto const& generics = definition->generics;
            if (typeArguments.size() != generics.size())
            {
                report(std::format("'{}' expects {}, got {}",
                                   _facts.describe(target),
                                   counted(generics.size(), "type argument", "type arguments"),
                                   typeArguments.size()));
                return std::nullopt;
            }
            for (auto const index: std::views::iota(std::size_t { 0 }, generics.size()))
                for (auto const constraint: generics[index])
                    _facts.requireConstraint(typeArguments[index], constraint, _generics, _id);
            return definition;
        }

        void checkValue(Target const& target, std::span<TypeId const> typeArguments)
        {
            auto const definition = resolve(target, typeArguments);
            if (!definition)
                return;
            if (!definition->callMarks.empty())
            {
                reportMarkedValue(target);
                return;
            }
            _facts.expectType(
                _expr.type, { .type = definition->type, .arguments = typeArguments }, _name, _id);
        }

        void reportMarkedValue(Target const& target)
        {
            report(std::format("'{}' has marks and can only be called directly", _facts.describe(target)));
        }

        /// Checks the children as arguments of a function, and the node's type as what remains of its type.
        void checkArguments(TypeId function, std::span<TypeId const> typeArguments)
        {
            // checkDeclarations() reports a type that does not fit the arity.
            auto const signature = _facts.signatureOf(function, _expr.children.size());
            if (!signature)
                return;
            for (auto const index: indices())
                expectChild(index, { .type = signature->parameters[index], .arguments = typeArguments });
            _facts.expectType(
                _expr.type, { .type = signature->result, .arguments = typeArguments }, _name, _id);
        }

        void checkMarks()
        {
            auto const required = requiredMarks(_facts.tree(), _expr);
            auto actual = std::vector<MarkKind> {};
            for (auto const mark: _expr.marks)
                actual.push_back(_facts.tree().mark(mark).kind);
            if (actual == required)
                return;

            auto unexpected = actual;
            auto isComplete = true;
            for (auto const kind: required)
            {
                if (auto const found = std::ranges::find(unexpected, kind); found != unexpected.end())
                {
                    unexpected.erase(found);
                    continue;
                }
                report(std::format("missing mark {}", toString(kind)));
                isComplete = false;
            }
            for (auto const kind: unexpected)
                report(std::format("unexpected mark {}", toString(kind)));
            if (isComplete && unexpected.empty())
                report(std::format("the marks of {} are not in order", _name));
        }

        Facts& _facts;
        ExprId _id;
        Expr const& _expr;
        std::string_view _name;
        std::span<Generic const> _generics;
    };
} // namespace

void checkMentionedType(
    Facts& facts, TypeId type, std::string_view name, std::span<Generic const> generics, ExprId where)
{
    facts.checkNames(type, where);
    if (facts.genericsNeeded(type) > generics.size())
        facts.report(where,
                     std::format("{} uses type variable {}, but there are {} here",
                                 name,
                                 facts.genericsNeeded(type) - 1,
                                 generics.size()));
}

void checkNode(Facts& facts, ExprId id, std::span<Generic const> generics)
{
    NodeChecker { facts, id, generics }.check();
}

} // namespace endo::typedtree::validation
