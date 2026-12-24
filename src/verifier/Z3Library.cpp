// SPDX-License-Identifier: Apache-2.0
#include <filesystem>
#include <format>
#include <optional>

#include <z3.h>

#include <platform/InstallPaths.hpp>
#include <verifier/Z3Library.hpp>

#ifdef ENDO_Z3_LIBRARY
    #if defined(_WIN32)
        #include <windows.h>
    #else
        #include <dlfcn.h>
    #endif
#endif

namespace endo::verifier
{

namespace
{
    /// The functions of Z3 that are used here.
    struct Functions
    {
        decltype(&::Z3_global_param_set) setParameter = nullptr;     ///< See Z3_global_param_set().
        decltype(&::Z3_get_full_version) fullVersion = nullptr;      ///< See Z3_get_full_version().
        decltype(&::Z3_mk_config) makeConfig = nullptr;              ///< See Z3_mk_config().
        decltype(&::Z3_del_config) deleteConfig = nullptr;           ///< See Z3_del_config().
        decltype(&::Z3_mk_context) makeContext = nullptr;            ///< See Z3_mk_context().
        decltype(&::Z3_del_context) deleteContext = nullptr;         ///< See Z3_del_context().
        decltype(&::Z3_set_error_handler) setErrorHandler = nullptr; ///< See Z3_set_error_handler().
        decltype(&::Z3_eval_smtlib2_string) evaluate = nullptr;      ///< See Z3_eval_smtlib2_string().
    };

#ifdef ENDO_Z3_LIBRARY
    /// Opens a library. It is never closed: the process ends with it.
    /// @return Its handle, or null.
    [[nodiscard]] auto openLibrary(std::filesystem::path const& path)
    {
    #if defined(_WIN32)
        // What it needs is looked for beside it, and not in the folder of the user.
        return LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    #else
        return dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    #endif
    }

    /// Finds a function in a library.
    /// @return Whether it is there.
    template <typename Library, typename Function>
    [[nodiscard]] bool find(Library library, char const* name, Function& function)
    {
    #if defined(_WIN32)
        function = reinterpret_cast<Function>(GetProcAddress(library, name));
    #else
        function = reinterpret_cast<Function>(dlsym(library, name));
    #endif
        return function != nullptr;
    }

    [[nodiscard]] std::optional<std::filesystem::path> libraryFile()
    {
        auto const program = platform::executablePath();
        if (!program)
            return std::nullopt;
        // The same place in an installed endo and in the folder where it was built.
        return program->parent_path().parent_path() / "lib" / "endo" / ENDO_Z3_LIBRARY;
    }

    [[nodiscard]] std::optional<Functions> load()
    {
        auto const file = libraryFile();
        if (!file)
            return std::nullopt;
        auto* const library = openLibrary(*file);
        if (library == nullptr)
            return std::nullopt;
        auto z3 = Functions {};
        auto const isWhole = find(library, "Z3_global_param_set", z3.setParameter)
                             && find(library, "Z3_get_full_version", z3.fullVersion)
                             && find(library, "Z3_mk_config", z3.makeConfig)
                             && find(library, "Z3_del_config", z3.deleteConfig)
                             && find(library, "Z3_mk_context", z3.makeContext)
                             && find(library, "Z3_del_context", z3.deleteContext)
                             && find(library, "Z3_set_error_handler", z3.setErrorHandler)
                             && find(library, "Z3_eval_smtlib2_string", z3.evaluate);
        return isWhole ? std::optional { z3 } : std::nullopt;
    }
#else
    [[nodiscard]] std::optional<std::filesystem::path> libraryFile()
    {
        auto const program = platform::executablePath();
        return program ? std::optional { std::filesystem::path { *program } } : std::nullopt;
    }

    [[nodiscard]] std::optional<Functions> load()
    {
        return Functions { .setParameter = &::Z3_global_param_set,
                           .fullVersion = &::Z3_get_full_version,
                           .makeConfig = &::Z3_mk_config,
                           .deleteConfig = &::Z3_del_config,
                           .makeContext = &::Z3_mk_context,
                           .deleteContext = &::Z3_del_context,
                           .setErrorHandler = &::Z3_set_error_handler,
                           .evaluate = &::Z3_eval_smtlib2_string };
    }
#endif

    class Z3 final: public ScriptRunner
    {
      public:
        explicit Z3(Functions const& functions): _functions { functions }
        {
            // In megabytes. A question that needs more is answered with `unknown`.
            _functions.setParameter("memory_max_size", "2048");
        }

        [[nodiscard]] std::string identity() const override
        {
            return std::format("Z3 {}", _functions.fullVersion());
        }

        [[nodiscard]] std::string run(std::string const& script) override
        {
            // A context of its own for each script: an answer must not depend on the questions before.
            auto* const config = _functions.makeConfig();
            auto* const context = _functions.makeContext(config);
            _functions.deleteConfig(config);
            if (context == nullptr)
                return {};
            // The one that it has otherwise ends the process. An error is also in what it writes.
            _functions.setErrorHandler(context, [](Z3_context, Z3_error_code) {});
            auto const* const written = _functions.evaluate(context, script.c_str());
            // The text belongs to the context.
            auto text = std::string { written == nullptr ? "" : written };
            _functions.deleteContext(context);
            return text;
        }

      private:
        Functions _functions;
    };
} // namespace

std::unique_ptr<ScriptRunner> loadZ3()
{
    auto const functions = load();
    return functions ? std::make_unique<Z3>(*functions) : nullptr;
}

std::optional<std::filesystem::path> z3File()
{
    return libraryFile();
}

} // namespace endo::verifier
