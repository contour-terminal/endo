// SPDX-License-Identifier: Apache-2.0
// A check of the effects that does not use the way in which they are found: what the code of a script
// mentions, it does. It is coarse on purpose, so that it finds an effect that gets lost on a way of which no
// other test thinks.
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Checker.hpp>
#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using core::platform::testing::InMemoryFileSystem;
using endo::typedtree::BindingId;
using endo::typedtree::Effect;
using endo::typedtree::EffectSet;

namespace
{

/// Collects what the code mentions that the top-level code of a file can reach by names.
class Mentions
{
  public:
    explicit Mentions(ExaminedFile const& file): _file { file }
    {
        for (auto const& [index, binding]: std::views::enumerate(file.typed.resolved.bindings))
            _names.emplace(binding.node,
                           TopLevelRef { .binding = BindingId { static_cast<std::uint32_t>(index) } });
        for (auto const& statement: file.typed.resolved.file.statements)
            findFunctions(*statement);
        for (auto const& statement: file.typed.resolved.file.statements)
            visit(*statement);
        while (!_open.empty())
        {
            auto const* const body = _open.back();
            _open.pop_back();
            visit(*body);
        }
    }

    /// @return The effects of all built-in functions, commands and imported functions among them.
    [[nodiscard]] EffectSet effects() const noexcept { return _effects; }

  private:
    /// @return Whether a definition does nothing until somebody calls it.
    [[nodiscard]] static bool isFunction(syntax::Binding const& binding)
    {
        return binding.body != nullptr
               && (!binding.parameters.empty() || std::holds_alternative<syntax::Lambda>(binding.body->node));
    }

    /// @return The definitions of a statement; null for anything else.
    [[nodiscard]] static syntax::Let const* letOf(auto const& node)
    {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Stmt>)
            return std::get_if<syntax::Let>(&node.node);
        else
            return nullptr;
    }

    /// @return Whether a definition stands at the top level, also in a module of the file.
    [[nodiscard]] bool isTopLevel(syntax::Binding const& binding) const
    {
        return _names.contains(binding.target->id);
    }

    void findFunctions(auto const& node)
    {
        if (auto const* const let = letOf(node))
            for (auto const& binding: let->bindings)
                if (isTopLevel(binding) && isFunction(binding))
                    _functions.emplace(_names.at(binding.target->id), binding.body.get());
        syntax::forEachChild(node, [&](auto const& child) { findFunctions(child); });
    }

    void add(EffectScheme const& effects)
    {
        for (auto const& arrow: effects.arrows)
            _effects = _effects | arrow.own;
    }

    void add(Target const& target)
    {
        if (auto const* const builtin = std::get_if<BuiltinRef>(&target))
        {
            if (auto const* const function = builtInLibrary().catalogue.findFunction(builtin->name))
                add(function->effects);
        }
        else if (auto const* const name = std::get_if<TopLevelRef>(&target))
        {
            if (auto const function = _functions.find(*name);
                function != _functions.end() && _seen.insert(*name).second)
                _open.push_back(function->second);
        }
        else if (auto const* const import = std::get_if<ImportRef>(&target))
        {
            for (auto const& module: _file.imported | std::views::values)
                if (module->name == import->module)
                    if (auto const value = module->values.find(import->name);
                        value != module->values.end() && value->second.effects)
                    {
                        add(value->second.effects->type);
                        if (value->second.effects->get)
                            _effects = _effects | value->second.effects->get->own;
                    }
        }
    }

    void add(syntax::CommandExpr const& command)
    {
        for (auto const& stage: command.stages)
            if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
            {
                auto const* const builtin = builtinCommandOf(*program);
                _effects = _effects | (builtin != nullptr ? builtin->effects : EffectSet { Effect::Process });
            }
    }

    void visit(auto const& node)
    {
        if (auto const* const let = letOf(node))
        {
            // A function does nothing until somebody mentions it.
            for (auto const& binding: let->bindings)
                if (!isTopLevel(binding) || !isFunction(binding))
                    syntax::forEachChild(binding, [&](auto const& child) { visit(child); });
            return;
        }
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
        {
            if (auto const target = _file.typed.resolved.targets.find(node.id);
                target != _file.typed.resolved.targets.end())
                add(target->second);
            if (auto const member = _file.typed.members.find(node.id); member != _file.typed.members.end())
                add(member->second.function);
            if (auto const* const command = std::get_if<syntax::CommandExpr>(&node.node))
                add(*command);
        }
        syntax::forEachChild(node, [&](auto const& child) { visit(child); });
    }

    ExaminedFile const& _file;
    std::map<syntax::NodeId, TopLevelRef> _names;          ///< Those at the top level, at their patterns.
    std::map<TopLevelRef, syntax::Expr const*> _functions; ///< The bodies of those at the top level.
    std::set<TopLevelRef> _seen;
    std::vector<syntax::Expr const*> _open; ///< Bodies that are still to be looked at.
    EffectSet _effects;
};

/// @return What effect-exceptions.txt allows: `file: effects`.
[[nodiscard]] std::set<std::string> exceptions()
{
    auto result = std::set<std::string> {};
    for (auto const part: syntax::testing::readFile(ENDO_EFFECT_EXCEPTIONS) | std::views::split('\n'))
    {
        auto line = std::string_view { part };
        line = line.substr(0, line.find('#'));
        line = line.substr(0, line.find_last_not_of(" \r") + 1);
        if (!line.empty())
            result.emplace(line);
    }
    return result;
}

} // namespace

TEST_CASE("Effects: no program of the corpus loses one", "[frontend][effects][corpus]")
{
    auto const programs = syntax::testing::corpus(ENDO_STRICT_TESTS_DIR);
    auto files = InMemoryFileSystem {};
    for (auto const& program: programs)
        REQUIRE(files.writeFile("/" + program.name, program.source).has_value());
    auto source = FileModuleSource { files, {} };
    auto checker = Checker { builtInLibrary().catalogue, source, EffectChecks::On };
    auto lost = std::set<std::string> {};
    auto count = 0;
    for (auto const& program: programs)
    {
        INFO(program.name);
        auto const file = checker.examine(program.source, "/" / syntax::testing::pathOf(program));
        // A mistake that is reported is not lost.
        if (!file.typed.effects || !file.faultyModules.empty() || haveErrors(file.diagnostics))
            continue;
        ++count;
        auto const& main = file.typed.effects->main;
        auto const missing =
            Mentions { file }.effects() - endo::typedtree::withImplied(main.effects.own | main.complete);
        if (missing != EffectSet {})
            lost.insert(std::format("{}: {}", program.name, toString(missing)));
    }
    CHECK(count > 1000);
    CHECK(lost == exceptions());
}

TEST_CASE("Effects: what a program mentions is seen", "[frontend][effects]")
{
    auto files = InMemoryFileSystem {};
    REQUIRE(files.writeFile("/Tools.endo", "let now (): i64 uses clock, random = rand 1 2\n").has_value());
    auto source = FileModuleSource { files, {} };
    auto checker = Checker { builtInLibrary().catalogue, source, EffectChecks::On };
    auto const mentioned = [&](std::string const& text) {
        return toString(Mentions { checker.examine(text, "/t.endo") }.effects());
    };
    CHECK(mentioned("let f () = println 1\n") == "none");
    CHECK(mentioned("let f () = println 1\nlet g () = f ()\ng ()\n") == "console");
    CHECK(mentioned("let f = fun () -> println 1\nf ()\n") == "console");
    CHECK(mentioned("let g () =\n    let f () = println 1\n    f ()\ng ()\n") == "console");
    CHECK(mentioned("let f () = & git status\n") == "none");
    CHECK(mentioned("& git status\n") == "process");
    CHECK(mentioned("& cat a.txt\n") == "fs.read");
    CHECK(mentioned("import Tools\nignore (Tools.now ())\n") == "clock, random");
    CHECK(mentioned("import Tools\nlet f () = Tools.now ()\n") == "none");
}
