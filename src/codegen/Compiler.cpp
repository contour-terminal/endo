// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <codegen/Counted.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/DebugScopes.hpp>
#include <codegen/FunctionValues.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/Linking.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/Representation.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <codegen/TypeDescriptions.hpp>
#include <isoline/binary/Encoder.hpp>
#include <runtime/RuntimeModule.hpp>
#include <typedtree/Validator.hpp>

namespace endo::codegen
{

namespace
{
    /// A top-level function whose body is still to be written.
    struct PendingFunction
    {
        typedtree::BindingId id;           ///< Its number in the tree.
        typedtree::Function const* source; ///< The function in the tree.
        CallTarget target;                 ///< The function in the module.
        FunctionBuilder* code;             ///< Its body.
    };

    /// Adds a top-level function to the module, without a body.
    /// @param module The module under construction.
    /// @param id The number of the function in the tree.
    /// @param function The function in the tree.
    /// @param generic The functions that return their result in generic form.
    std::expected<PendingFunction, CompileError> declareFunction(
        ModuleContext& module,
        typedtree::BindingId id,
        typedtree::Function const& function,
        std::set<typedtree::BindingId> const& generic)
    {
        auto const& tree = module.tree();
        auto const& body = tree.expr(function.body);
        auto const& name = tree.binding(id).name;
        if (auto checked = requireChecked(function.notChecked, body.range); !checked)
            return std::unexpected { std::move(checked).error() };

        auto const at = [&](CompileError error) {
            error.range = body.range;
            return error;
        };
        auto parameters = std::vector<Representation> {};
        for (auto const& param: function.params)
        {
            auto representation = representationOf(module, param.type);
            if (!representation)
                return std::unexpected { at(std::move(representation).error()) };
            parameters.push_back(*representation);
        }
        return representationOf(module, body.type).transform_error(at).transform([&](auto const& ofBody) {
            auto const result = generic.contains(id) ? GenericRepresentation : ofBody;
            auto& builder = module.builder();
            auto target = CallTarget {
                .function = {},
                .parameters = std::move(parameters),
                .result = result,
                .descriptions = module.isCounted() ? tree.binding(id).generics.size() : 0,
            };
            auto& code = builder.addFunction(builder.internType(signatureOf(target)), name);
            target.function = code.ref();
            module.declare(id, target);
            return PendingFunction {
                .id = id, .source = &function, .target = std::move(target), .code = &code
            };
        });
    }

    /// Whether the code of @p kind refers to the top-level binding @p id, not counting its children.
    bool refersTo(typedtree::ExprKind const& kind, typedtree::BindingId id)
    {
        auto const isIt = [&](typedtree::Target const& target) {
            return target == typedtree::Target { typedtree::TopLevelRef { id } };
        };
        return std::visit(core::Overloaded {
                              [&](typedtree::CallDirectExpr const& call) { return isIt(call.target); },
                              [&](typedtree::PartialExpr const& partial) { return isIt(partial.target); },
                              [&](typedtree::TopLevelExpr const& value) { return isIt(value.target); },
                              [&](typedtree::BlockExpr const& block) {
                                  return std::ranges::any_of(
                                      block.cleanup, isIt, &typedtree::LocalCleanup::close);
                              },
                              [](auto const&) { return false; },
                          },
                          kind);
    }

    /// Whether a function mentions itself.
    bool mentionsItself(typedtree::Tree const& tree, PendingFunction const& function)
    {
        auto pending = std::vector { function.source->body };
        while (!pending.empty())
        {
            auto const& expr = tree.expr(pending.back());
            pending.pop_back();
            if (refersTo(expr.kind, function.id))
                return true;
            pending.append_range(expr.children);
            for (auto const& arm: typedtree::armsOf(expr))
            {
                pending.push_back(arm.body);
                if (arm.guard)
                    pending.push_back(*arm.guard);
            }
        }
        return false;
    }

    /// A function of the library whose definition in Endo is for the proofs, and slow: counted.wat has a
    /// faster one that gives the same. It gets the only argument, a list, and the description of the first
    /// type variable.
    struct FasterFunction
    {
        std::string_view name;   ///< The function in Prelude.endo.
        std::string_view import; ///< The one in counted.wat.
    };

    constexpr auto FasterFunctions = std::array {
        FasterFunction { .name = "distinct", .import = "distinct" },
        FasterFunction { .name = "grouped", .import = "grouped" },
    };

    /// @return The faster function to be called instead of the body of a function, or null if there is none.
    FasterFunction const* fasterOf(ModuleContext const& module, typedtree::BindingId id)
    {
        auto const& tree = module.tree();
        if (!module.isCounted() || libraryModuleOf(tree.fileName()) != libraryModuleOf("Prelude.endo"))
            return nullptr;
        auto const rows = std::span { FasterFunctions };
        auto const row = std::ranges::find(rows, tree.binding(id).name, &FasterFunction::name);
        return row != rows.end() ? &*row : nullptr;
    }

    /// Writes the body of a top-level function.
    Lowered defineFunction(ModuleContext& module, PendingFunction const& pending)
    {
        auto& code = *pending.code;
        module.startOwner(pending.id);
        auto lowering = Lowering { module, code, pending.target.result };
        // Behind the parameters, but known first, as a debugger needs them for those.
        auto position = static_cast<uint32_t>(
            std::ranges::count_if(pending.target.parameters,
                                  [](Representation const& it) { return it.layout != Layout::Nothing; }));
        auto descriptions = std::vector<Local> {};
        for ([[maybe_unused]] auto const each:
             std::views::iota(std::size_t { 0 }, pending.target.descriptions))
            descriptions.push_back(code.parameter(position++));
        lowering.setDescriptions(std::move(descriptions));
        position = 0;
        for (auto const& [param, representation]:
             std::views::zip(pending.source->params, pending.target.parameters))
        {
            auto place = LocalStorage::Place {};
            if (representation.layout != Layout::Nothing)
            {
                auto const parameter = code.parameter(position++);
                code.setName(parameter, param.name);
                place = parameter;
            }
            lowering.bind(param.local, LocalStorage { place, representation });
        }
        code.at(module.tree().expr(pending.source->body).range);
        if (auto const* const faster = fasterOf(module, pending.id))
        {
            code.emit(wasm::Opcode::LocalGet, code.parameter(0));
            pushDescriptionOf(lowering, 0);
            code.emit(wasm::Opcode::Call,
                      module.countedFunction(
                          faster->import, { .params = { wasm::I32, wasm::I32 }, .results = { wasm::I32 } }));
            return {};
        }
        // A program can run forever only through a loop or a function that can be entered again from itself.
        if (pending.source->group || mentionsItself(module.tree(), pending))
            lowering.countdown().count();
        return lowering.lowerAs(pending.source->body, pending.target.result).transform([&] {
            if (code.ranges().empty())
                code.leaveEmpty();
        });
    }

    /// Whether what @p resource closes stays open when the program has ended.
    bool outlivesProgram(typedtree::Tree const& tree, typedtree::BindingCleanup const& resource)
    {
        return !tree.sessionName().empty() && tree.binding(resource.binding).outlivesCommand;
    }

    /// Writes a function without parameters that runs top-level statements and closes top-level values.
    /// @param module The module under construction.
    /// @param name What to export it as.
    /// @param statements The statements.
    /// @param cleanup What to close, in the order of binding.
    Lowered defineProgram(ModuleContext& module,
                          std::string_view name,
                          std::span<typedtree::ExprId const> statements,
                          std::span<typedtree::BindingCleanup const> cleanup)
    {
        auto& builder = module.builder();
        auto& code = builder.addFunction(module.runtimeType("program"), name);
        builder.exportAs(name, code.ref());
        // Without statements there is nothing to close either: a value gets its value in one of them.
        auto const& all = module.tree().main().statements;
        auto const range = all.empty() ? typedtree::SourceRange {} : module.tree().expr(all.back()).range;
        code.at(range);
        module.startOwner(std::nullopt);
        auto lowering = Lowering { module, code, Representation {}, BodyKind::Main };
        // A value can get its value deep in a statement, so each scope starts at the first one and asks at
        // its end whether there is something to close. The last value is closed first.
        auto body = std::function<Lowered()> { [&] { return lowering.lowerAll(statements); } };
        for (auto const& resource: cleanup | std::views::reverse)
            body = [&, inner = std::move(body)] {
                return lowering.exits().withCleanup(
                    Representation {},
                    inner,
                    { .run =
                          [&] {
                              return closeResource(lowering,
                                                   resource.close,
                                                   typedtree::TopLevelExpr { .target = { resource.binding },
                                                                             .typeArguments = {} },
                                                   range);
                          },
                      .pushIsNeeded =
                          [&] {
                              module.value(resource.binding).readIsSet(code);
                              if (!resource.when)
                                  return;
                              // Its flag gets its value in front of it.
                              module.value(*resource.when).read(code);
                              code.emit(wasm::Opcode::I32And);
                          },
                      .otherwise = {},
                      .behind = {} });
            };
        return body().transform([&] {
            if (code.ranges().empty())
                code.leaveEmpty();
        });
    }

    /// Writes the function that runs the top-level statements, and for a session the one that closes what
    /// outlives it.
    Lowered defineMain(ModuleContext& module)
    {
        auto const& tree = module.tree();
        auto const& main = tree.main();
        auto atTheEnd = std::vector<typedtree::BindingCleanup> {};
        auto later = std::vector<typedtree::BindingCleanup> {};
        for (auto const& resource: main.cleanup)
            (outlivesProgram(tree, resource) ? later : atTheEnd).push_back(resource);
        return defineProgram(module, "main", main.statements, atTheEnd).and_then([&] {
            return later.empty() ? Lowered {} : defineProgram(module, SessionCleanupName, {}, later);
        });
    }

    /// The place where a top-level value gets its value.
    std::optional<typedtree::SourceRange> initialisationOf(typedtree::Tree const& tree,
                                                           typedtree::BindingId id)
    {
        auto expressions = std::views::iota(uint32_t { 0 })
                           | std::views::transform([](uint32_t index) { return typedtree::ExprId { index }; })
                           | std::views::take_while([&](typedtree::ExprId it) { return tree.contains(it); });
        for (auto const it: expressions)
        {
            auto const* const init = std::get_if<typedtree::InitTopLevelExpr>(&tree.expr(it).kind);
            if (init != nullptr && init->binding == id)
                return tree.expr(it).range;
        }
        return std::nullopt;
    }

    /// Adds a top-level value to the module, without its value.
    Lowered declareValue(ModuleContext& module, typedtree::BindingId id)
    {
        auto const& tree = module.tree();
        auto const& binding = tree.binding(id);
        return representationOf(module, binding.type)
            .transform([&](Representation const& representation) { module.declareValue(id, representation); })
            .transform_error([&](CompileError error) {
                error.message += std::format(", such as the top-level value '{}'", binding.name);
                error.range = initialisationOf(tree, id);
                return error;
            });
    }

    /// The place of a top-level binding: the body of a function, or where a value gets its value.
    std::optional<typedtree::SourceRange> placeOf(typedtree::Tree const& tree, typedtree::BindingId id)
    {
        auto const* const function = std::get_if<typedtree::Function>(&tree.binding(id).definition);
        return function != nullptr ? tree.expr(function->body).range : initialisationOf(tree, id);
    }

    /// Exports what other modules can import.
    Lowered exportBindings(ModuleContext& module)
    {
        auto const names = typedtree::exportNamesOf(module.tree());
        auto seen = std::set<std::string_view> {};
        for (auto const& [index, name]: std::views::enumerate(names))
        {
            if (!name)
                continue;
            auto const id = typedtree::BindingId { static_cast<uint32_t>(index) };
            // The tree's document does not say which of them another module would get.
            if (!seen.insert(*name).second)
                return notSupported(std::format("a module that exports two bindings named '{}'", *name),
                                    placeOf(module.tree(), id));
            if (auto exported = exportBinding(module, id, *name); !exported)
                return exported;
        }
        return {};
    }

    /// What a value is exported as that ends with a session. No name in the source has a `#`.
    std::string endingValueName(std::size_t binding)
    {
        return std::format("#{}", binding);
    }

    /// Writes and exports a function for each counted value of a session that lets go of what the value
    /// holds.
    void defineReleases(ModuleContext& module)
    {
        auto const& tree = module.tree();
        auto const names = typedtree::exportNamesOf(tree);
        auto& builder = module.builder();
        for (auto const& [index, binding]: std::views::enumerate(tree.bindings()))
        {
            if (!std::holds_alternative<typedtree::Value>(binding.definition))
                continue;
            auto const storage = module.value(typedtree::BindingId { static_cast<uint32_t>(index) });
            auto const global = storage.global();
            if (!global || !canHaveUsers(storage.representation()))
                continue;
            auto& code = builder.addFunction(builder.internType(wasm::FuncType {}), "release");
            code.at(typedtree::SourceRange {});
            auto lowering = Lowering { module, code, Representation {} };
            auto const value = code.temporary(storage.representation().value);
            code.emit(wasm::Opcode::GlobalGet, *global);
            code.emit(wasm::Opcode::LocalSet, value);
            // First, so that nobody finds a value there that has ended.
            code.constI32(static_cast<int32_t>(UnsetCounted));
            code.emit(wasm::Opcode::GlobalSet, *global);
            release(lowering, storage.representation(), value);
            auto const position = static_cast<std::size_t>(index);
            builder.exportAs(releaseNameOf(endingValueName(position)), code.ref());
            if (auto const& name = names[position])
                builder.exportAs(releaseNameOf(plainExportName(*name)), code.ref());
        }
    }

    /// Writes all functions of the module.
    Lowered define(ModuleContext& module)
    {
        auto const& tree = module.tree();
        if (auto checked = requireChecked(tree.main().notChecked, std::nullopt); !checked)
            return checked;

        if (auto defined = module.objects().defineDeclared(); !defined)
            return defined;

        // All are declared first, as those of a group call each other.
        // A function with counted values returns each in the form of its type.
        auto const generic =
            module.isCounted() ? std::set<typedtree::BindingId> {} : functionsWithGenericResult(tree);
        auto pending = std::vector<PendingFunction> {};
        for (auto const& [index, binding]: std::views::enumerate(tree.bindings()))
        {
            auto const id = typedtree::BindingId { static_cast<uint32_t>(index) };
            if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
            {
                auto declared = declareFunction(module, id, *function, generic);
                if (!declared)
                    return std::unexpected { std::move(declared).error() };
                pending.push_back(*std::move(declared));
            }
            else if (auto declared = declareValue(module, id); !declared)
            {
                return declared;
            }
        }
        for (auto const& function: pending)
            if (auto defined = defineFunction(module, function); !defined)
                return defined;
        if (auto exported = exportBindings(module); !exported)
            return exported;
        if (module.isCounted() && !tree.sessionName().empty())
            defineReleases(module);
        return defineMain(module);
    }

    /// The modules that have to run before a file: first those of the library, then those it imports.
    std::vector<std::string> importsOf(typedtree::Tree const& tree)
    {
        auto library = std::set<std::string_view> {};
        for (auto const& used: tree.usedFunctions())
            if (auto const* const reference = std::get_if<typedtree::BuiltinRef>(&used.target))
                if (auto const* const builtin = findBuiltin(reference->name);
                    builtin != nullptr && builtin->home == BuiltinHome::Library)
                    library.insert(builtin->module);
        auto imports = std::vector<std::string> { library.begin(), library.end() };
        imports.append_range(tree.usedModules());
        return imports;
    }

    /// Exports the values that end with a session, so that whoever runs it can let go of what they hold.
    /// @return What they are exported as.
    std::vector<std::string> exportEndingValues(ModuleContext& module)
    {
        auto names = std::vector<std::string> {};
        for (auto const& [index, binding]: std::views::enumerate(module.tree().bindings()))
        {
            if (binding.outlivesCommand || !std::holds_alternative<typedtree::Value>(binding.definition))
                continue;
            auto const& storage = module.value(typedtree::BindingId { static_cast<uint32_t>(index) });
            auto const global = storage.global();
            if (!global
                || (storage.representation().value.kind != wasm::ValueKind::Ref
                    && !canHaveUsers(storage.representation())))
                continue;
            names.push_back(endingValueName(static_cast<std::size_t>(index)));
            module.builder().exportAs(names.back(), *global);
        }
        return names;
    }

    /// What only a session has; nothing for every other tree.
    std::optional<SessionParts> sessionPartsOf(ModuleContext& module)
    {
        auto const& tree = module.tree();
        if (tree.sessionName().empty())
            return std::nullopt;
        auto const names = typedtree::exportNamesOf(tree);
        auto parts = SessionParts {};
        parts.endingValues = exportEndingValues(module);
        for (auto const& [binding, name]: std::views::zip(tree.bindings(), names))
            parts.bindings.push_back({ .kind = std::holds_alternative<typedtree::Value>(binding.definition)
                                                   ? SessionBinding::Kind::Value
                                                   : SessionBinding::Kind::Function,
                                       .isExported = name.has_value() });
        for (auto const& resource: tree.main().cleanup)
            if (outlivesProgram(tree, resource))
                parts.closedLater.push_back(
                    plainExportName(names[std::to_underlying(resource.binding)].value_or(std::string {})));
        return parts;
    }

    /// The fields of a declared type, for a debugger.
    std::vector<DebugFields> fieldsOf(typedtree::TypeDecl const& declaration)
    {
        auto const typesOf = [](std::vector<typedtree::Field> const& fields) {
            return fields | std::views::transform(&typedtree::Field::type) | std::ranges::to<std::vector>();
        };
        auto const namesOf = [](std::vector<typedtree::Field> const& fields) {
            return fields | std::views::transform(&typedtree::Field::name) | std::ranges::to<std::vector>();
        };
        if (auto const* const record = std::get_if<typedtree::RecordDecl>(&declaration.definition))
            return { { .caseName = {}, .types = typesOf(record->fields), .names = namesOf(record->fields) } };
        auto cases = std::vector<DebugFields> {};
        if (auto const* const declared = std::get_if<typedtree::UnionDecl>(&declaration.definition))
            for (auto const& each: declared->cases)
                cases.push_back(
                    { .caseName = each.name, .types = typesOf(each.fields), .names = namesOf(each.fields) });
        return cases;
    }

    /// The variables of the module, for a debugger.
    DebugTables debugTablesOf(ModuleContext& module)
    {
        auto const& tree = module.tree();
        auto& builder = module.builder();
        auto tables = DebugTables { .types = tree.types(), .variables = {}, .values = {}, .main = 0 };
        tables.isCounted = module.isCounted();

        // The code of an owner is written in one go.
        auto known = std::map<typedtree::LocalId, SourceLocal> {};
        auto home = std::map<typedtree::LocalId, uint32_t> {};
        auto const isSameOwner = [](auto const& left, auto const& right) {
            return left.owner == right.owner;
        };
        for (auto const& ofOwner: module.boundLocals() | std::views::chunk_by(isSameOwner))
        {
            known = localsOf(tree, ofOwner.front().owner);
            home.clear();
            for (auto const& bound: ofOwner)
            {
                auto const source = known.find(bound.local);
                if (source == known.end() || source->second.name.empty())
                    continue;
                // The function that binds a local is the first one, since a lambda copies its value.
                auto const function = builder.indexOf(bound.function);
                auto const isHome = home.try_emplace(bound.local, function).first->second == function;
                tables.variables.push_back({ .function = function,
                                             .name = source->second.name,
                                             .kind = isHome ? source->second.kind : VariableKind::Captured,
                                             .place = bound.place,
                                             .type = source->second.type,
                                             .runtimeType = std::string { bound.runtimeType },
                                             .descriptions = bound.descriptions,
                                             .visible = source->second.visible });
            }
        }
        std::ranges::stable_sort(tables.variables, {}, &DebugVariable::function);

        for (auto const& [index, binding]: std::views::enumerate(tree.bindings()))
        {
            if (!std::holds_alternative<typedtree::Value>(binding.definition) || binding.name.empty())
                continue;
            auto const id = typedtree::BindingId { static_cast<uint32_t>(index) };
            auto const& storage = module.value(id);
            auto const set = initialisationOf(tree, id).value_or(typedtree::SourceRange {});
            tables.values.push_back(
                { .name = binding.name,
                  .global = storage.global().transform([&](GlobalRef it) { return builder.indexOf(it); }),
                  .type = binding.type,
                  .runtimeType = std::string { storage.representation().runtimeType },
                  .setAt = { .line = set.endLine, .column = set.endColumn },
                  .isMutable = binding.isMutable });
        }
        for (auto const& declarations: { tree.typeDecls(), tree.usedTypes() })
            for (auto const& declaration: declarations)
                tables.declared.try_emplace({ declaration.module, declaration.name }, fieldsOf(declaration));
        // The last one of the name: a function of the user can be called `main`, too.
        for (auto const& function: builder.functions())
            if (function.name() == "main")
                tables.main = builder.indexOf(function.ref());
        return tables;
    }

    /// Assembles the module and what the session needs to know about it.
    CompiledModule assemble(ModuleContext& module)
    {
        auto const& tree = module.tree();
        auto& builder = module.builder();
        auto session = sessionPartsOf(module);
        auto compiled = CompiledModule {
            .name = std::string { tree.moduleName() },
            .file = tree.fileName(),
            .imports = importsOf(tree),
            .bytes = wasm::encodeModule(builder.finish()),
            .positions = {},
            .localNames = {},
            .marks = tree.marks() | std::ranges::to<std::vector>(),
            .commands = module.takeCommands(),
            .tables = module.takeTables(),
            .session = std::move(session),
            .usesThreads = module.threadPlaces() > 0,
            .debug = debugTablesOf(module),
        };
        for (auto const& function: builder.functions())
        {
            auto const index = builder.indexOf(function.ref());
            for (auto const& [instruction, range, role]:
                 std::views::zip(std::views::iota(uint32_t { 0 }), function.ranges(), function.roles()))
            {
                // Functions that nothing in the source stands for have no range.
                if (range == typedtree::SourceRange {})
                    continue;
                compiled.positions.push_back(
                    { .function = index, .instruction = instruction, .range = range, .role = role });
            }
            for (auto& local: function.localNames())
                compiled.localNames.push_back(
                    { .function = index, .local = local.index, .name = std::move(local.name) });
        }
        return compiled;
    }

    /// The types of the runtime module, which is the same for every compilation.
    std::expected<RuntimeTypes, std::string> const& runtimeTypes()
    {
        static auto const types = RuntimeTypes::read(runtime::runtimeModule());
        return types;
    }

    /// Refuses a tree that breaks a rule. Lowering relies on all of them: some broken trees would give a
    /// module that loads and does something else.
    Lowered requireValid(typedtree::Tree const& tree)
    {
        auto const errors = typedtree::validate(tree);
        if (errors.empty())
            return {};
        auto const& [message, where] = errors.front();
        return std::unexpected { CompileError {
            .message = std::format("invalid tree: {}", message),
            .range = where.transform([&](typedtree::ExprId id) { return tree.expr(id).range; }),
        } };
    }

    /// The error for a mistake that is not the user's.
    std::unexpected<CompileError> defect(std::string_view what)
    {
        return std::unexpected { CompileError {
            .message = std::format("this is a defect of the compiler: {}", what), .range = std::nullopt } };
    }

    /// Compiles a tree.
    /// @param addMore Adds to the module what goes beyond the tree.
    /// @param lastUses Where all functions are done with their values, if those are counted.
    /// @param sharing As CountedCode::sharing.
    std::expected<CompiledModule, CompileError> compileWith(
        typedtree::Tree const& tree,
        typedtree::ProofTable const& proofs,
        InterruptChecks interrupts,
        std::function<void(ModuleContext&)> const& addMore,
        std::optional<LastUses> lastUses = std::nullopt,
        MemorySharing sharing = MemorySharing::Shared)
    try
    {
        if (auto valid = requireValid(tree); !valid)
            return std::unexpected { std::move(valid).error() };
        auto const& types = runtimeTypes();
        if (!types)
            return defect(types.error());
        auto const name = tree.moduleName();
        auto builder = ModuleBuilder { name.empty() ? std::string_view { tree.fileName() } : name };
        auto module = ModuleContext { tree,
                                      proofs,
                                      *types,
                                      builder,
                                      std::move(lastUses),
                                      sharing == MemorySharing::Shared ? wasm::Sharing::Shared
                                                                       : wasm::Sharing::Unshared };
        if (interrupts == InterruptChecks::Everywhere)
            builder.checkEverywhere({ .isWanted = module.runtimeGlobal("ask_everywhere"),
                                      .ask = module.runtimeFunction("check") });
        return define(module).transform([&] {
            addMore(module);
            return assemble(module);
        });
    }
    catch (std::bad_alloc const&)
    {
        throw;
    }
    catch (NotCountedYet const& error)
    {
        return std::unexpected { CompileError {
            .message = error.what(), .range = std::nullopt, .kind = CompileErrorKind::NotSupported } };
    }
    catch (std::exception const& error)
    {
        return defect(error.what());
    }

    /// Where all functions and statements of a tree are done with their values.
    std::expected<LastUses, CompileError> lastUsesOf(typedtree::Tree const& tree, ValueEnd end)
    {
        auto all = LastUses {};
        auto const add = [&](typedtree::ExprId body, Locals const& params) -> Lowered {
            auto found = findLastUses(tree, body, params, {}, end);
            if (!found)
                return notSupported(typedtree::nodeInfo(tree.expr(found.error().expr).kind).name,
                                    tree.expr(found.error().expr).range);
            // No expression is in two of them.
            all.uses.merge(found->uses);
            all.captures.merge(found->captures);
            all.atStart.merge(found->atStart);
            all.whenSkipped.merge(found->whenSkipped);
            all.whenRefused.merge(found->whenRefused);
            all.atEnd.merge(found->atEnd);
            all.atExit.merge(found->atExit);
            all.replacing.merge(found->replacing);
            all.unused.merge(found->unused);
            all.unusedFunctions.merge(found->unusedFunctions);
            all.leftBehind.merge(found->leftBehind);
            all.afterExit.merge(found->afterExit);
            all.afterFinally.merge(found->afterFinally);
            all.whenAbandoned.merge(found->whenAbandoned);
            return {};
        };
        for (auto const& binding: tree.bindings())
            if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
            {
                auto params = Locals {};
                for (auto const& param: function->params)
                    params.insert(param.local);
                if (auto added = add(function->body, params); !added)
                    return std::unexpected { std::move(added).error() };
            }
        for (auto const statement: tree.main().statements)
            if (auto added = add(statement, {}); !added)
                return std::unexpected { std::move(added).error() };
        return all;
    }
} // namespace

std::expected<CompiledModule, CompileError> compile(typedtree::Tree const& tree,
                                                    typedtree::ProofTable const& proofs,
                                                    InterruptChecks interrupts)
{
    return compileWith(tree, proofs, interrupts, [](ModuleContext&) {});
}

std::expected<CompiledModule, CompileError> compileCounted(typedtree::Tree const& tree,
                                                           typedtree::ProofTable const& proofs,
                                                           CountedCode const& how)
{
    // The search for last uses relies on a valid tree, too.
    return requireValid(tree)
        .and_then([&] { return lastUsesOf(tree, how.end); })
        .and_then([&](LastUses lastUses) {
            return compileWith(
                tree, proofs, how.interrupts, [](ModuleContext&) {}, std::move(lastUses), how.sharing);
        });
}

std::string questionValueName(typedtree::BindingId binding)
{
    return std::format("#value:{}", std::to_underlying(binding));
}

std::expected<Question, CompileError> compileQuestion(typedtree::Tree const& tree,
                                                      typedtree::BindingId function,
                                                      ValueMemory memory)
{
    auto result = Representation {};
    auto lastUses = std::optional<LastUses> {};
    if (memory == ValueMemory::Counted)
    {
        auto found = requireValid(tree).and_then([&] { return lastUsesOf(tree, ValueEnd::WithLastUse); });
        if (!found)
            return std::unexpected { std::move(found).error() };
        lastUses = *std::move(found);
    }
    return compileWith(
               tree,
               {},
               InterruptChecks::InLongRuns,
               [&](ModuleContext& module) {
                   auto const& target = module.function(function);
                   module.builder().exportAs(QuestionName, target.function);
                   result = target.result;
                   for (auto const& [index, binding]: std::views::enumerate(tree.bindings()))
                   {
                       auto const id = typedtree::BindingId { static_cast<uint32_t>(index) };
                       if (!std::holds_alternative<typedtree::Value>(binding.definition))
                           continue;
                       if (auto const global = module.value(id).global())
                           module.builder().exportAs(questionValueName(id), *global);
                   }
               },
               std::move(lastUses))
        .transform([&](CompiledModule module) {
            return Question { .module = std::move(module),
                              .runtimeType = std::string { result.runtimeType },
                              .hasResult = result.layout != Layout::Nothing };
        });
}

std::expected<CompiledModule, CompileError> compileLibrary(typedtree::Tree const& tree,
                                                           typedtree::ProofTable const& proofs,
                                                           ValueMemory memory,
                                                           MemorySharing sharing)
{
    auto compiled = memory == ValueMemory::Counted ? compileCounted(tree, proofs, { .sharing = sharing })
                                                   : compile(tree, proofs);
    return std::move(compiled).transform([&](CompiledModule module) {
        module.name = libraryModuleOf(tree.fileName());
        return module;
    });
}

} // namespace endo::codegen
