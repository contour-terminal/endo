// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend
{

std::string_view textAt(std::string_view source, SourceRange const& place)
{
    // Finds a character by its line and column, which count from 1.
    auto const offsetOf = [&](uint32_t line, uint32_t column) {
        auto rest = source;
        for ([[maybe_unused]] auto const skipped: std::views::iota(uint32_t { 1 }, line))
            rest.remove_prefix(std::min(rest.find('\n'), rest.size() - 1) + 1);
        for ([[maybe_unused]] auto const skipped: std::views::iota(uint32_t { 1 }, column))
            rest.remove_prefix(rest.empty() ? std::size_t { 0 } : firstCharacterOf(rest).length);
        return source.size() - rest.size();
    };
    // An internal error can have no place at all, which is line 0.
    if (source.empty() || place.line == 0 || place.line != place.endLine)
        return {};
    auto const start = offsetOf(place.line, place.column);
    return source.substr(start, offsetOf(place.endLine, place.endColumn) - start);
}

namespace
{
    [[nodiscard]] syntax::Expr const* expressionOf(syntax::File const& file)
    {
        auto const* const line = file.statements.size() == 1
                                     ? std::get_if<syntax::ExprStmt>(&file.statements.front()->node)
                                     : nullptr;
        return line == nullptr ? nullptr : line->expr.get();
    }

    /// What is said of an operand of `&&` that ends like a command.
    constexpr auto GotUnit = std::string_view { "expected bool, got unit" };
    constexpr auto GotResult = std::string_view { "expected bool, got result<" };

    [[nodiscard]] bool endsLikeCommand(Diagnostic const& diagnostic) noexcept
    {
        return diagnostic.message == GotUnit || diagnostic.message.starts_with(GotResult);
    }

    /// @return Whether a message is about a function behind a `|>` whose value ends like a command, where a
    ///         bool is needed: `("a" |> println) && …`.
    [[nodiscard]] bool endsLikeCommandInPipe(Diagnostic const& diagnostic) noexcept
    {
        constexpr auto Got = std::string_view { "-> bool, got " };
        auto const message = std::string_view { diagnostic.message };
        auto const position = message.find(Got);
        if (!message.starts_with("expected ") || position == std::string_view::npos)
            return false;
        auto const actual = message.substr(position + Got.size());
        return actual.ends_with("-> unit") || (actual.contains("-> result<") && actual.ends_with('>'));
    }

    /// @return The expression without the parentheses around it.
    [[nodiscard]] syntax::Expr const* withoutParens(syntax::Expr const* expr)
    {
        while (auto const* const paren = std::get_if<syntax::Paren>(&expr->node))
            expr = paren->inner.get();
        return expr;
    }

    /// @return The expression as a `|>`; null if it is something else.
    [[nodiscard]] syntax::Binary const* pipeIn(syntax::Expr const* expr)
    {
        auto const* const pipe = expr == nullptr ? nullptr : std::get_if<syntax::Binary>(&expr->node);
        return pipe != nullptr && pipe->op == syntax::BinaryOp::Pipe ? pipe : nullptr;
    }

    /// @return The expression as a `&&` or `||`; null if it is something else.
    [[nodiscard]] syntax::Binary const* conditionIn(syntax::Expr const* expr)
    {
        auto const* const both = expr == nullptr ? nullptr : std::get_if<syntax::Binary>(&expr->node);
        auto const isCondition =
            both != nullptr && (both->op == syntax::BinaryOp::And || both->op == syntax::BinaryOp::Or);
        return isCondition ? both : nullptr;
    }

    /// @return Whether the first operand of `a && b || c` ends like a command.
    [[nodiscard]] DividedByType dividedByType(TypedFile const& file, std::span<Diagnostic const> diagnostics)
    {
        auto const* first = expressionOf(file.resolved.file);
        if (conditionIn(first) == nullptr)
            return DividedByType::No;
        while (auto const* const both = conditionIn(first))
            first = both->left.get();
        // The message is about what stands in the parentheses.
        first = withoutParens(first);
        auto const* const pipe = pipeIn(first);
        auto const isAboutFirst = [&](Diagnostic const& diagnostic) {
            return (diagnostic.range == first->range && endsLikeCommand(diagnostic))
                   || (pipe != nullptr && diagnostic.range == withoutParens(pipe->right.get())->range
                       && endsLikeCommandInPipe(diagnostic));
        };
        return std::ranges::any_of(diagnostics, isAboutFirst) ? DividedByType::Yes : DividedByType::No;
    }

    /// @param diagnostics All that is wrong.
    /// @param wrong What is wrong with the operand behind a `&&` or `||`.
    /// @return What to write instead of `x > 3 && println "big"`; empty if something in front of it is wrong,
    ///         too.
    [[nodiscard]] std::string hintForCondition(TypedFile const& file,
                                               std::string_view source,
                                               std::span<Diagnostic const> diagnostics,
                                               Diagnostic const& wrong)
    {
        auto const* both = conditionIn(expressionOf(file.resolved.file));
        while (both != nullptr && both->right->range != wrong.range)
            both = conditionIn(both->left.get());
        if (both == nullptr)
            return {};
        auto const isInFront = [&](Diagnostic const& diagnostic) {
            return diagnostic.severity == Severity::Error && &diagnostic != &wrong
                   && startOf(diagnostic.range) < startOf(both->right->range);
        };
        auto const condition = textAt(source, both->left->range);
        auto const operand = textAt(source, both->right->range);
        if (condition.empty() || operand.empty() || std::ranges::any_of(diagnostics, isInFront))
            return {};
        // Nothing else would look at the result there.
        auto const action =
            wrong.message == GotUnit ? std::string { operand } : std::format("({})?", operand);
        return both->op == syntax::BinaryOp::And ? std::format("if {} then {}", condition, action)
                                                 : std::format("if not ({}) then {}", condition, action);
    }

    /// @param message A message about a type that is not known, which ends with what is known of it.
    /// @return That type, with `i64` for what is missing.
    [[nodiscard]] std::string exampleOfType(std::string_view message)
    {
        constexpr auto Before = std::string_view { "only that it is " };
        auto const start = message.find(Before);
        if (start == std::string_view::npos)
            return "TYPE";
        auto example = std::string {};
        auto rest = message.substr(start + Before.size());
        while (!rest.empty())
        {
            auto const isVariable = rest.front() == '\'';
            auto const length =
                isVariable
                    ? std::min(rest.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789", 1), rest.size())
                    : std::size_t { 1 };
            example += isVariable ? std::string_view { "i64" } : rest.substr(0, length);
            rest.remove_prefix(length);
        }
        return example;
    }

    /// @return How to write the type of `let mut xs = []`; empty if something else is wrong.
    [[nodiscard]] std::string hintForType(TypedFile const& file, Diagnostic const& unknown)
    {
        auto const& statements = file.resolved.file.statements;
        auto const* const let =
            statements.size() == 1 ? std::get_if<syntax::Let>(&statements.front()->node) : nullptr;
        if (let == nullptr || let->bindings.size() != 1)
            return {};
        auto const& binding = let->bindings.front();
        auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
        if (name == nullptr || !binding.parameters.empty()
            || (binding.target->range != unknown.range && binding.body->range != unknown.range))
            return {};
        return std::format("write its type, as in let {}{}: {} = …",
                           let->kind == syntax::LetKind::Mutable ? "mut " : "",
                           name->name,
                           exampleOfType(unknown.message));
    }

    /// @param place The function in a pipeline whose value the next command cannot read.
    /// @return How to pass the value of `cat f | (lines) | (length)` on; empty if no single function follows.
    [[nodiscard]] std::string hintForPassedValue(TypedFile const& file,
                                                 std::string_view source,
                                                 SourceRange const& place)
    {
        auto const* const expr = expressionOf(file.resolved.file);
        auto const* const command = expr == nullptr ? nullptr : std::get_if<syntax::CommandExpr>(&expr->node);
        if (command == nullptr || command->stages.size() < 2)
            return {};
        auto const isInPlace = [&](syntax::Stage const& stage) {
            auto const* const function = std::get_if<syntax::FunctionStage>(&stage);
            return function != nullptr && function->function->range.line == place.line
                   && function->function->range.column <= place.column
                   && function->function->range.endColumn >= place.endColumn;
        };
        auto const& giver = command->stages[command->stages.size() - 2];
        auto const* const taker = std::get_if<syntax::FunctionStage>(&command->stages.back());
        auto const* const taken = taker == nullptr ? nullptr : taker->function.get();
        if (taken == nullptr || !isInPlace(giver))
            return {};
        // Between the two functions stands `) | (`.
        auto const front = textAt(source,
                                  { .line = expr->range.line,
                                    .column = expr->range.column,
                                    .endLine = place.endLine,
                                    .endColumn = place.endColumn });
        auto const* const paren = std::get_if<syntax::Paren>(&taken->node);
        auto const* const shown = paren == nullptr || !paren->inner ? taken : paren->inner.get();
        auto const next = textAt(source, shown->range);
        if (front.empty() || next.empty())
            return {};
        return std::format("({}{}))? |> {}", front.starts_with('&') ? "" : "& ", front, next);
    }

    /// Says of `"a" |> println && println "b"` how it is read: there, `&&` comes before `|>`.
    void explainConditionInPipe(std::vector<Diagnostic>& diagnostics,
                                TypedFile const& file,
                                std::string_view source)
    {
        auto const* const expr = expressionOf(file.resolved.file);
        auto const* const pipe = pipeIn(expr);
        auto const* innermost = pipe == nullptr ? nullptr : conditionIn(pipe->right.get());
        if (innermost == nullptr)
            return;
        while (auto const* const inner = conditionIn(innermost->left.get()))
            innermost = inner;
        auto const& function = *innermost->left;
        auto const isAboutFunction = [&](Diagnostic const& diagnostic) {
            return diagnostic.message.starts_with("expected bool, got ")
                   && (diagnostic.range == function.range
                       || diagnostic.range == withoutParens(&function)->range);
        };
        auto const& operand = *pipe->right;
        auto const value = textAt(source, pipe->left->range);
        auto const whole = textAt(source, operand.range);
        auto const called = textAt(source, function.range);
        if (value.empty() || whole.empty() || !whole.starts_with(called)
            || std::ranges::none_of(diagnostics, isAboutFunction))
            return;
        // They are about the types of the operand, which nobody means.
        std::erase_if(diagnostics, [&](Diagnostic const& diagnostic) {
            return diagnostic.message.starts_with("expected ")
                   && startOf(diagnostic.range) >= startOf(operand.range);
        });
        diagnostics.insert(
            diagnostics.begin(),
            { .severity = Severity::Error,
              .message = std::format("'{}' belongs to what stands behind the '|>' here: {} would go to {}",
                                     innermost->op == syntax::BinaryOp::And ? "&&" : "||",
                                     value,
                                     whole),
              .file = file.resolved.file.name,
              .range = operand.range,
              .hint = std::format("write ({} |> {}){}", value, called, whole.substr(called.size())) });
    }

    /// @param wrong What is wrong with an operand.
    /// @return What to write instead of `exit $CODE`, since a variable is a text; empty if it is not that.
    [[nodiscard]] std::string hintForExit(TypedFile const& file,
                                          std::string_view source,
                                          Diagnostic const& wrong)
    {
        auto const* const expr = expressionOf(file.resolved.file);
        auto const* const call = expr == nullptr ? nullptr : std::get_if<syntax::Call>(&expr->node);
        auto const* const callee =
            call == nullptr ? nullptr : std::get_if<syntax::BuiltinName>(&call->callee->node);
        auto const code = textAt(source, wrong.range);
        if (callee == nullptr || callee->name != "exit" || !code.starts_with('$')
            || call->arguments.front()->range != wrong.range)
            return {};
        return std::format("write exit (parseI64 {} ?| 1)", code);
    }

    /// Replaces hints for files by those that fit to a line.
    void sharpen(std::vector<Diagnostic>& diagnostics, TypedFile const& file, std::string_view source)
    {
        for (auto& diagnostic: diagnostics)
        {
            auto hint = std::string {};
            if (endsLikeCommand(diagnostic))
                hint = hintForCondition(file, source, diagnostics, diagnostic);
            else if (diagnostic.message.starts_with("the next command reads str"))
                hint = hintForPassedValue(file, source, diagnostic.range);
            else if (diagnostic.message.starts_with(UnknownTypeMessage))
                hint = hintForType(file, diagnostic);
            else if (diagnostic.message == "expected i64, got str")
                hint = hintForExit(file, source, diagnostic);
            else if (auto const word = textAt(source, diagnostic.range);
                     diagnostic.message.starts_with("'cd' takes one directory, not") && word.starts_with('$'))
                hint = std::format("write cd \"{}\"", word);
            if (!hint.empty())
                diagnostic.hint = std::move(hint);
        }
        explainConditionInPipe(diagnostics, file, source);
        // The tree of a `$NAME` has it twice.
        auto const isSame = [](Diagnostic const& one, Diagnostic const& other) {
            return one.range == other.range && one.message == other.message;
        };
        auto const same = std::ranges::unique(diagnostics, isSame);
        diagnostics.erase(same.begin(), same.end());
    }

    /// Says of an unknown name that its definition failed.
    void explainUndefined(std::vector<Diagnostic>& diagnostics,
                          PromptScope const& scope,
                          std::string_view source)
    {
        // An unknown name with arguments behind it is taken for a command.
        constexpr auto Starts = std::to_array<std::string_view>(
            { "unknown name '", "unknown module '", "commands in files start with '&'" });
        for (auto& diagnostic: diagnostics)
        {
            if (std::ranges::none_of(Starts,
                                     [&](auto const start) { return diagnostic.message.starts_with(start); }))
                continue;
            auto const name = syntax::simpleName(textAt(source, diagnostic.range));
            auto const why = scope.whyUndefined(name);
            if (why.empty())
                continue;
            diagnostic = { .severity = diagnostic.severity,
                           .message = syntax::undefinedMessage(name, why),
                           .file = diagnostic.file,
                           .range = diagnostic.range,
                           .hint = "write it again" };
        }
    }

    /// Says of a command without `&` in a body or in parentheses what is wrong there.
    void rewordForLine(std::vector<Diagnostic>& diagnostics)
    {
        constexpr auto InFile = std::string_view { "commands in files start" };
        for (auto& diagnostic: diagnostics)
            if (diagnostic.message.starts_with(InFile))
                diagnostic.message.replace(0, InFile.size(), "here, commands start");
    }

    /// Reports what a typed line cannot have, but a file can.
    void checkTyped(syntax::File const& file, Diagnostics& diagnostics)
    {
        auto const isPrivate = [](auto const& node) {
            if constexpr (requires { node.visibility; })
                return node.visibility == syntax::Visibility::Private;
            else
                return false;
        };
        for (auto const& statement: file.statements)
            if (std::visit(isPrivate, statement->node))
                diagnostics.error(statement->range, "'private' has no meaning at the prompt", "leave it out");
        // A `decreases` runs without a proof, as in a file. Most of what is written with `where` is checked;
        // the code generator refuses the rest.
        for (auto const& each: findClauses(file))
            if (each.word != "decreases" && each.word != "where")
                diagnostics.notSupported(each.range, std::format("'{}' is not supported yet", each.word));
    }

    /// @param name A value whose definition did not run.
    [[nodiscard]] std::string noValueMessage(std::string_view name)
    {
        return std::format("'{}' has no value, since the command that defines it did not run", name);
    }

    /// @param name A name that an `import` or `open` should have brought.
    [[nodiscard]] std::string notThereMessage(std::string_view name)
    {
        return syntax::isCapitalized(name)
                   ? std::format("'{}' is not there, since the command that brings it did not run", name)
                   : noValueMessage(name);
    }

    /// @param target What a name refers to.
    /// @return The error if that did not run; empty otherwise.
    [[nodiscard]] std::string whyNotRun(Target const& target)
    {
        auto const ofType = [&](TypeRef const& type, std::string_view name) {
            return didNotRun(type.module)
                       ? std::format("'{}' is not defined, since the command that defines it did not run",
                                     name)
                       : std::string {};
        };
        if (auto const* const value = std::get_if<ImportRef>(&target))
            return didNotRun(value->module) ? noValueMessage(writtenName(value->name)) : std::string {};
        if (auto const* const item = std::get_if<CaseRef>(&target))
            return ofType(item->type, item->name);
        if (auto const* const type = std::get_if<TypeRef>(&target))
            return ofType(*type, type->name);
        if (auto const* const attempt = std::get_if<TryRef>(&target))
            return ofType(attempt->type, attempt->type.name);
        return {};
    }

    /// @return The name of the variable that the parser has read as `$NAME`; empty if it is something else.
    [[nodiscard]] std::string_view variableIn(syntax::Expr const& expr)
    {
        auto const* const call = std::get_if<syntax::Call>(&expr.node);
        auto const* const callee =
            call == nullptr ? nullptr : std::get_if<syntax::BuiltinName>(&call->callee->node);
        if (callee == nullptr || callee->name != "env" || call->arguments.size() != 1)
            return {};
        auto const* const name = std::get_if<syntax::StringLit>(&call->arguments.front()->node);
        return name == nullptr ? std::string_view {} : name->value;
    }

    /// Reports each name that an earlier part of the line should have defined, but did not. An older
    /// definition never steps in.
    void checkNotRun(ResolvedFile const& names, PromptScope const& scope, Diagnostics& diagnostics)
    {
        auto const visit = [&](this auto const& self, auto const& node) -> void {
            if constexpr (requires { names.targets.find(node.id); })
                if (auto const target = names.targets.find(node.id); target != names.targets.end())
                    if (auto message = whyNotRun(target->second); !message.empty())
                        diagnostics.error(node.range, std::move(message));
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
                // The tree of a word that is only `$NAME` has it twice.
                if (auto const name = variableIn(node);
                    !name.empty() && scope.isMissing(name)
                    && !std::ranges::contains(diagnostics.all(), node.range, &Diagnostic::range))
                    diagnostics.error(node.range, noValueMessage(name));
            syntax::forEachChild(node, self);
        };
        for (auto const& statement: names.file.statements)
            visit(*statement);
    }

    /// Reports each use of a module that an earlier part of the line should have imported, but did not.
    /// @param names A part without errors, so nothing else can be the reason why a name is not known.
    void checkLost(ResolvedFile const& names, Diagnostics& diagnostics)
    {
        for (auto const& statement: names.file.statements)
        {
            auto const* const open = std::get_if<syntax::OpenStmt>(&statement->node);
            if (open != nullptr && names.opened->isUnknown())
                diagnostics.error(open->module.range, notThereMessage(open->module.name));
        }
        for (auto const& lost: names.lost)
            diagnostics.error(lost.range, notThereMessage(lost.name));
    }

} // namespace

void addSessionsOf(typedtree::TypeTable const& types, ModuleExports const& known, ModuleExports& sessions)
{
    for (auto const id: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
        if (auto const* const named = std::get_if<typedtree::NamedType>(&types[typedtree::TypeId { id }]))
            if (auto const session = known.find(named->module); session != known.end())
                sessions.insert(*session);
}

BroughtNames broughtBy(ResolvedFile const& names, ModuleExports const& imported)
{
    auto brought = BroughtNames {};
    for (auto const& statement: names.file.statements)
        if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
        {
            auto const& name = import->module.name;
            if (auto const module = imported.find(name); module != imported.end())
                brought.imports.insert(*module);
            else
                brought.failedImports.push_back(name);
        }
        else if (std::holds_alternative<syntax::OpenStmt>(statement->node))
        {
            brought.opened = names.opened;
        }
    return brought;
}

CheckedPart checkPart(syntax::File file,
                      std::string_view source,
                      SessionPart const& part,
                      PromptScope const& scope,
                      Catalogue const& catalogue,
                      ModuleExports const& imported,
                      EffectChecks effects,
                      ImportedModules modules)
{
    auto diagnostics = Diagnostics { file.name };
    if (file.name.empty())
        checkTyped(file, diagnostics);
    // A typed line can do with the properties of the shell what init.endo can.
    auto const access = file.name.empty() ? PropertyAccess::Full : propertyAccessOf(file.name);
    auto names = resolve(std::move(file),
                         typedtree::FileKind::Session,
                         catalogue,
                         imported,
                         diagnostics,
                         access,
                         &scope.table());
    auto result = CheckedPart {};
    result.brought = broughtBy(names, imported);
    auto notRun = Diagnostics { names.file.name };
    checkNotRun(names, scope, notRun);
    if (!diagnostics.hasErrors())
        checkLost(names, notRun);
    if (notRun.hasErrors())
    {
        result.interface = std::make_shared<ModuleInterface const>(interfaceOf(names, part.session));
        result.diagnostics = notRun.all() | std::ranges::to<std::vector>();
        return result;
    }
    auto needed = scope.exportsFor(names);
    needed.insert(imported.begin(), imported.end());
    auto const shown = scope.shownTypes();
    auto known = needed;
    known.insert(shown.records.begin(), shown.records.end());
    result.typed = infer(std::move(names), catalogue, known, diagnostics, &shown.names);
    auto& typed = *result.typed;
    result.imported = needed;
    addSessionsOf(typed.types, known, result.imported);
    checkExhaustiveness(typed, catalogue, known, diagnostics);
    auto ownership = checkRules(typed, catalogue, known, diagnostics, &part);
    // What has the wrong type can seem to have any effects, or none.
    if (effects == EffectChecks::Off)
    {
        // Such a name can only be a slip.
        auto reports = Reports {};
        checkEffectNames(typed.resolved.file, typedtree::FileKind::Session, reports);
        std::move(reports).moveTo(diagnostics);
    }
    else if (!diagnostics.hasErrors())
    {
        examineEffects(typed,
                       ownership,
                       { .checks = effects,
                         .place = EffectPlace::TypedLine,
                         .modules = modules,
                         .extent = FileExtent::Whole },
                       catalogue,
                       known,
                       diagnostics);
    }

    if (!diagnostics.hasErrors())
        result.tree = lower(typed, ownership, catalogue, known, diagnostics, &part);
    result.ownership = std::move(ownership);
    result.diagnostics = diagnostics.all() | std::ranges::to<std::vector>();
    result.divided = dividedByType(typed, result.diagnostics);
    sharpen(result.diagnostics, typed, source);
    explainUndefined(result.diagnostics, scope, source);
    if (typed.resolved.file.name.empty())
        rewordForLine(result.diagnostics);
    if (diagnostics.hasErrors())
        result.tree.reset();
    if (!result.tree)
    {
        result.interface = std::make_shared<ModuleInterface const>(interfaceOf(typed.resolved, part.session));
        return result;
    }
    // Of the records in scope, the interface holds only those that the part uses.
    addSessionsOf(result.tree->types(), known, needed);
    result.interface =
        std::make_shared<ModuleInterface const>(interfaceOf(typed, part.session, needed, &result.ownership));
    result.uses = usesOf(*result.tree);
    result.uses.nameChange = std::max(part.nameChange, scope.nameChangeOf(*result.tree));
    return result;
}

} // namespace endo::frontend
