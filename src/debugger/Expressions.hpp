// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Expressions.hpp
/// Expressions that a user asks a debugger about, checked and compiled for a place in the program.
///
/// An expression is checked as the body of a function that is added to the end of the file it is about. The
/// variables of the place are its parameters. So names, types and effects have the rules of the language, and
/// what has an effect or may never end is refused.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <debugger/DebuggedModules.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Modules.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <runtime/SharedModule.hpp>
#include <typedtree/Tree.hpp>

namespace endo::debugger
{

/// @param file A file, however it is written.
/// @return The path by which it is told apart from others.
[[nodiscard]] std::filesystem::path identityOf(std::filesystem::path const& file);

/// The files of a program as they were when it was launched, whatever becomes of them while it runs.
class KeptSources final: public frontend::ModuleSource
{
  public:
    /// @param files Where the files are; must outlive this object.
    /// @param moduleFolders Where modules are looked for besides.
    KeptSources(core::platform::FileSystem const& files, std::vector<std::filesystem::path> moduleFolders):
        _found { files, std::move(moduleFolders) }
    {
    }

    /// Notes the text of the program itself.
    /// @param file Its file.
    /// @param text The text.
    void keep(std::filesystem::path const& file, std::string text);

    /// Finds nothing new from now on.
    void close() noexcept { _isClosed = true; }

    /// @param file A file of the program.
    /// @return Its text; null if it is none.
    [[nodiscard]] std::string const* textOf(std::filesystem::path const& file) const;

    [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override;

    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
    {
        return _found.canonical(path);
    }

    void forgetFiles() override {}

  private:
    using Loaded = std::expected<frontend::LoadedModule, frontend::ImportError>;

    frontend::FileModuleSource _found;
    std::map<std::pair<std::string, std::filesystem::path>, Loaded> _modules; ///< By name and importer.
    std::map<std::filesystem::path, std::string> _texts;                      ///< By identityOf().
    bool _isClosed = false;
};

/// A compiled expression. Only the thread of the program may use it once it was asked for there.
struct Expression
{
    /// What the function of the expression gets, in the order of its parameters. Of the two, one is there;
    /// both point into the tables of the module that the expression is about.
    struct Argument
    {
        codegen::DebugVariable const* variable = nullptr;
        codegen::DebugValue const* value = nullptr;
    };

    /// A top-level value that it uses, also in functions that it calls.
    struct UsedValue
    {
        codegen::DebugValue const* value = nullptr; ///< Never null. In the tables of the program's module.
        std::string name;                           ///< What the module of the expression exports it as.
    };

    std::shared_ptr<runtime::SharedModule const> module; ///< Exports the function as codegen::QuestionName.
    std::vector<Argument> arguments;                     ///< See Argument.
    std::vector<UsedValue> values;                       ///< See UsedValue.
    typedtree::TypeId type {};                           ///< Of the result, in the tables of `module`.
    std::string runtimeType;                             ///< Of the result, see codegen::Question.
    bool hasResult = false;                              ///< Whether there is one; else it is `()`.
    /// If values are counted: for each type variable of the function the number of the same one where the
    /// program has stopped. The function gets their descriptions behind its arguments.
    std::vector<uint32_t> typeVariables;
    std::optional<isoline::api::Instance> instance; ///< The module in the session, once it was used.

    /// @return Whether it is a `bool`.
    [[nodiscard]] bool isCondition() const;
};

/// A place in the program: where a frame stands, or a breakpoint.
struct ExpressionPlace
{
    SourceModule const* source = nullptr; ///< The module; never null.
    uint32_t function = 0;                ///< The index of the function.
    codegen::SourcePlace place;           ///< The place in the source.
};

/// Compiles expressions. Belongs to one thread.
class ExpressionCompiler
{
  public:
    /// An expression, or why there is none.
    using Result = std::expected<std::shared_ptr<Expression>, std::string>;

    /// @param sources The files of the program, which are kept.
    explicit ExpressionCompiler(std::unique_ptr<KeptSources> sources);

    /// @param where The place whose names it can use. Its module must outlive the expression.
    /// @param text The expression.
    /// @return It. The same place and text give the same one again.
    [[nodiscard]] Result compile(ExpressionPlace const& where, std::string_view text);

  private:
    [[nodiscard]] Result make(ExpressionPlace const& where, std::string_view text);

    std::unique_ptr<KeptSources> _sources; ///< Never null.
    frontend::Checker _checker;            ///< Keeps the modules that it has checked.
    std::map<std::pair<runtime::SharedModule const*, std::string>, Result>
        _known; ///< By the module and the place with the text.
};

/// @param message The message of a log point: text with expressions in braces.
/// @return The expression that gives it as a `str`.
[[nodiscard]] std::string expressionOfMessage(std::string_view message);

} // namespace endo::debugger
