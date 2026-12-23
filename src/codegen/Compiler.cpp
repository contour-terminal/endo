// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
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
#include <codegen/FunctionValues.hpp>
#include <codegen/Linking.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/Representation.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <isoline/binary/Encoder.hpp>
#include <runtime/RuntimeModule.hpp>
#include <typedtree/Validator.hpp>

namespace endo::codegen
{

namespace
{
    /// The name of the module that the file @p fileName declares: without directories and `.endo`.
    std::string moduleNameOf(std::string_view fileName)
    {
        fileName.remove_prefix(fileName.find_last_of("/\\") + 1);
        constexpr auto Extension = std::string_view { ".endo" };
        if (fileName.ends_with(Extension))
            fileName.remove_suffix(Extension.size());
        return std::string { fileName };
    }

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
            auto& code = builder.addFunction(builder.internType(signatureOf(parameters, result)), name);
            auto target = CallTarget {
                .function = code.ref(),
                .parameters = std::move(parameters),
                .result = result,
            };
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

    /// Writes the body of a top-level function.
    Lowered defineFunction(ModuleContext& module, PendingFunction const& pending)
    {
        auto& code = *pending.code;
        auto lowering = Lowering { module, code, pending.target.result };
        auto position = uint32_t { 0 };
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
        // A program can run forever only through a loop or a function that can be entered again from itself.
        if (pending.source->group || mentionsItself(module.tree(), pending))
            lowering.countdown().count();
        return lowering.lowerAs(pending.source->body, pending.target.result).transform([&] {
            if (code.ranges().empty())
                code.leaveEmpty();
        });
    }

    /// Writes the function that runs the top-level statements.
    Lowered defineMain(ModuleContext& module)
    {
        auto const& main = module.tree().main();
        auto& builder = module.builder();
        auto& code = builder.addFunction(module.runtimeType("program"), "main");
        builder.exportAs("main", code.ref());
        if (!main.statements.empty())
            code.at(module.tree().expr(main.statements.back()).range);
        auto lowering = Lowering { module, code, Representation {}, BodyKind::Main };
        // A value can get its value deep in a statement, so each scope starts at the first one and asks at
        // its end whether there is something to close. The last value is closed first.
        auto body = std::function<Lowered()> { [&] { return lowering.lowerAll(main.statements); } };
        for (auto const& resource: main.cleanup | std::views::reverse)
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
                                                   module.tree().expr(main.statements.back()).range);
                          },
                      .pushIsNeeded = [&] { module.value(resource.binding).readIsSet(code); } });
            };
        return body().transform([&] {
            if (code.ranges().empty())
                code.leaveEmpty();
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
        auto names = std::set<std::string_view> {};
        for (auto const& [index, binding]: std::views::enumerate(module.tree().bindings()))
        {
            auto const id = typedtree::BindingId { static_cast<uint32_t>(index) };
            // The tree's document does not say which of them another module would get.
            if (!binding.isPrivate && !names.insert(binding.name).second)
                return notSupported(
                    std::format("a module that exports two bindings named '{}'", binding.name),
                    placeOf(module.tree(), id));
            if (auto exported = exportBinding(module, id); !exported)
                return exported;
        }
        return {};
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
        auto const generic = functionsWithGenericResult(tree);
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
        if (tree.kind() == typedtree::FileKind::Module)
            if (auto exported = exportBindings(module); !exported)
                return exported;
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

    /// Assembles the module and what the session needs to know about it.
    CompiledModule assemble(typedtree::Tree const& tree,
                            std::string name,
                            ModuleBuilder& builder,
                            std::vector<CommandDescription> commands)
    {
        auto compiled = CompiledModule {
            .name = std::move(name),
            .file = tree.fileName(),
            .imports = importsOf(tree),
            .bytes = wasm::encodeModule(builder.finish()),
            .positions = {},
            .localNames = {},
            .marks = tree.marks() | std::ranges::to<std::vector>(),
            .commands = std::move(commands),
        };
        for (auto const& function: builder.functions())
        {
            auto const index = builder.indexOf(function.ref());
            for (auto const& [instruction, range]: std::views::enumerate(function.ranges()))
            {
                // Functions that nothing in the source stands for have no range.
                if (range == typedtree::SourceRange {})
                    continue;
                compiled.positions.push_back(
                    { .function = index, .instruction = static_cast<uint32_t>(instruction), .range = range });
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
} // namespace

std::expected<CompiledModule, CompileError> compile(typedtree::Tree const& tree,
                                                    typedtree::ProofTable const& proofs)
{
    try
    {
        if (auto valid = requireValid(tree); !valid)
            return std::unexpected { std::move(valid).error() };
        auto const& types = runtimeTypes();
        if (!types)
            return defect(types.error());
        auto name =
            tree.kind() == typedtree::FileKind::Module ? moduleNameOf(tree.fileName()) : std::string {};
        auto builder = ModuleBuilder { name.empty() ? tree.fileName() : name };
        auto module = ModuleContext { tree, proofs, *types, builder };
        return define(module).transform(
            [&] { return assemble(tree, std::move(name), builder, module.takeCommands()); });
    }
    catch (std::bad_alloc const&)
    {
        throw;
    }
    catch (std::exception const& error)
    {
        return defect(error.what());
    }
}

std::expected<CompiledModule, CompileError> compileLibrary(typedtree::Tree const& tree)
{
    return compile(tree, {}).transform([&](CompiledModule module) {
        module.name = libraryModuleOf(tree.fileName());
        return module;
    });
}

} // namespace endo::codegen
