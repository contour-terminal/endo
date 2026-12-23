// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <endo-language/ast/AST.hpp>
#include <endo-language/ast/Visitor.hpp>
#include <endo-language/builtins/CompilerBuiltinRegistry.hpp>
#include <endo-language/codegen/AnnotationTracker.hpp>
#include <endo-language/ide/CompletionItem.hpp>
#include <endo-language/ide/TypeRegistryCompletionAdapter.hpp>
#include <endo-language/sema/SemanticAnalyzer.hpp>
#include <endo-language/types/TypeInferencer.hpp>

#include <CoreVM/CoreVM.hpp>

#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace endo
{

// Forward declarations for module system
struct ModuleDescriptor;
class ModuleLoader;

/// Describes the return type category of a function for auto-wrapping support.
enum class ReturnKind // NOLINT(performance-enum-size)
{
    Plain,  ///< Function returns a plain value (no wrapping needed)
    Result, ///< Function returns a Result type (Ok/Error)
    Option, ///< Function returns an Option type (Some/None)
};

/// Persistent state for F# definitions that survives across REPL prompts.
///
/// When running interactively, `let` function definitions (including `let rec`)
/// are stored here so that subsequent prompts can call previously defined functions.
///
/// Owned by the Shell; passed to IRGenerator::generate() for each execution.
struct FSharpPersistentState
{
    /// A persisted function definition (captures are not preserved across prompts).
    struct PersistedFunction
    {
        std::vector<std::string> parameters;                ///< Parameter names in order
        std::vector<std::optional<TypePtr>> parameterTypes; ///< Type annotations (parallel to parameters)
        std::optional<TypePtr> returnType;                  ///< Optional return type annotation
        ast::Expr const* body = nullptr;                    ///< Function body expression (for inlining)
        ReturnKind returnKind = ReturnKind::Plain;          ///< Whether function returns Result/Option type
        ast::Recursion recursion = ast::Recursion::None;    ///< Whether function is declared with `let rec`
        ast::ShellCaptureMode captureMode = ast::ShellCaptureMode::Capture; ///< Shell I/O capture mode
        bool hasVariadicParam = false; ///< True if last param is variadic (...args)
    };

    /// Function table persisted across REPL prompts (name -> function metadata).
    std::unordered_map<std::string, PersistedFunction> functions;

    /// Unit function names (functions with a single `()` parameter) for implicit calling at statement level.
    std::unordered_set<std::string> unitFunctions;

    /// A persisted value binding (re-evaluated at each prompt).
    struct PersistedValueBinding
    {
        std::string name;
        ast::Expr const* value; ///< Expression AST to re-evaluate each prompt
        bool isMutable;
        bool isObjectExpr; ///< Whether value is Option/Result/Tuple (for ORELEASE)
        CoreVM::LiteralType storageType = CoreVM::LiteralType::Void; ///< IR type of the stored value
        bool isExported = false;    ///< Whether binding is exported as environment variable
        std::string objectTypeName; ///< Record type name for completion (e.g., "TimeSpan", "FileInfo")
        bool isRefCell = false;     ///< Whether binding holds a ref cell
    };

    /// Value bindings persisted across REPL prompts, in definition order.
    std::vector<PersistedValueBinding> valueBindings;

    /// Saved runtime values for mutable bindings after each prompt execution.
    /// Maps binding name -> raw VM uint64_t value.
    std::unordered_map<std::string, uint64_t> mutableSnapshots;

    /// AST nodes retained to keep PersistedFunction::body pointers valid.
    std::vector<std::unique_ptr<ast::Statement>> retainedASTs;

    /// Record type field info for completion (type name -> field info with types).
    std::unordered_map<std::string, std::vector<RecordFieldInfo>> recordTypeFields;

    /// Output definition record type metadata (type name -> fields + ID).
    struct OutputDefRecordType
    {
        uint16_t typeId = 0;
        std::vector<CoreVM::FieldInfo> fields;
    };

    std::unordered_map<std::string, OutputDefRecordType> outputDefinitionTypes;

    /// Structured command name -> metadata (for IRGenerator lookup).
    struct StructuredCommandInfo
    {
        std::string builtinCallbackName;             ///< e.g., "structured_docker_ps"
        uint16_t recordTypeId = 0;                   ///< List element type ID
        std::string recordTypeName;                  ///< For _recordTypes lookup
        std::optional<std::string> defaultStringArg; ///< If set, command accepts 0 or 1 string args
    };

    /// Key format: "docker\0ps" (command + NUL + args joined by NUL)
    std::unordered_map<std::string, StructuredCommandInfo> structuredCommands;

    /// Maps simple command names to their output record type name for pipeline completion.
    /// e.g., "ls" -> "FileInfo", "ps" -> "ProcessInfo"
    std::unordered_map<std::string, std::string> commandOutputTypes;

    /// Module-level functions per type for completion (e.g., Option.map, DateTime.now).
    ModuleFunctionMap moduleFunctions;

    /// Maps variable name -> record type name for dot-completion type narrowing.
    /// e.g., "x" -> "TimeSpan" when `let x = TimeSpan.fromSeconds 5` was defined.
    std::unordered_map<std::string, std::string> variableTypes;

    /// A persisted property definition with get/set accessor AST pointers.
    struct PersistedProperty
    {
        ast::PropertyAccessor const* getter = nullptr; ///< Getter body (for read access)
        ast::PropertyAccessor const* setter = nullptr; ///< Setter body (for write access)
    };

    /// Properties persisted across REPL prompts (name -> accessor metadata).
    std::unordered_map<std::string, PersistedProperty> properties;

    /// Module loader with cache (persists across REPL prompts, ensures import-once).
    std::shared_ptr<ModuleLoader> moduleLoader;

    /// Describes a module whose names have been brought into scope via `open`.
    struct OpenedModuleEntry
    {
        std::string modulePath;                  ///< Dotted module path (e.g., "Math")
        std::vector<std::string> selectiveNames; ///< Empty = all; non-empty = selective open
    };

    /// Ordered list of opened module names (for re-establishing scope each prompt).
    std::vector<OpenedModuleEntry> openedModules;

    /// Module names that have been imported (for re-establishing qualified access each prompt).
    std::vector<std::string> importedModules;

    /// Path of the source file being compiled (for relative module resolution).
    std::optional<std::filesystem::path> sourceFilePath;
};

/// Generates IR code from an AST.
class IRGenerator final: public ast::Visitor
{
  public:
    /// Returns the underlying IR builder.
    [[nodiscard]] CoreVM::IRBuilder& builder() noexcept { return _builder; }

    /// Generates IR code from an AST.
    ///
    /// @param rootNode The root statement of the AST
    /// @param report Diagnostics report for error messages
    /// @param runtime Runtime instance for accessing builtins
    /// @param persistentState Optional persistent state for REPL sessions.
    ///        When non-null, previously defined functions are pre-loaded and
    ///        newly defined functions are stored back for future prompts.
    /// @return The generated IR program, or nullptr if errors occurred
    static std::unique_ptr<CoreVM::IRProgram> generate(ast::Statement const& rootNode,
                                                       CoreVM::diagnostics::Report& report,
                                                       CoreVM::Runtime& runtime,
                                                       FSharpPersistentState* persistentState = nullptr,
                                                       bool unusedValueDetection = false);

    /// Overload that accepts a pre-constructed SemanticAnalyzer for reuse.
    static std::unique_ptr<CoreVM::IRProgram> generate(ast::Statement const& rootNode,
                                                       CoreVM::diagnostics::Report& report,
                                                       CoreVM::Runtime& runtime,
                                                       SemanticAnalyzer& sema,
                                                       FSharpPersistentState* persistentState = nullptr,
                                                       bool unusedValueDetection = false);

  private:
    explicit IRGenerator(CoreVM::diagnostics::Report& report,
                         CoreVM::Runtime& runtime,
                         SemanticAnalyzer& sema);

    /// Finds a builtin function by its signature string.
    [[nodiscard]] CoreVM::NativeCallback* findCallback(std::string const& signature) const;

    CoreVM::Value* codegen(ast::Node const* node);

    /// Reports a type error at the current location.
    template <typename... Args>
    void reportTypeError(std::format_string<Args...> f, Args&&... args);

    /// Reports a type error with suggestions for fixing at the current location.
    template <typename... Args>
    void reportTypeErrorWithSuggestions(std::vector<std::string> suggestions,
                                        std::format_string<Args...> f,
                                        Args&&... args);

    /// Returns a user-facing type name for an Option/Result value, using annotations as fallback.
    /// The value must already be known to be Option or Result (via getObjectTypeId).
    [[nodiscard]] std::string wrappedTypeName(CoreVM::Value* value, uint16_t typeId);

    void visit(ast::BuiltinExitStmt const& node) override;
    void visit(ast::BuiltinExportStmt const& node) override;
    void visit(ast::BuiltinChDirStmt const& node) override;
    void visit(ast::BuiltinSetStmt const& node) override;
    void visit(ast::BuiltinReadStmt const& node) override;
    void visit(ast::CallPipeline const& node) override;
    void visit(ast::CommandFileSubst const& node) override;
    void visit(ast::CompoundStmt const& node) override;
    void visit(ast::FileDescriptor const& node) override;
    void visit(ast::LogicalAndStmt const& node) override;
    void visit(ast::LogicalOrStmt const& node) override;
    void visit(ast::InputRedirect const& node) override;
    void visit(ast::HereDocument const& node) override;
    void visit(ast::HereString const& node) override;
    void visit(ast::LiteralExpr const& node) override;
    void visit(ast::TildeExpr const& node) override;
    void visit(ast::GlobExpr const& node) override;
    void visit(ast::ConcatExpr const& node) override;
    void visit(ast::ArithExpansionExpr const& node) override;
    void visit(ast::ParamExpansionExpr const& node) override;
    void visit(ast::VariableExpr const& node) override;
    void visit(ast::BuiltinUnsetStmt const& node) override;
    void visit(ast::BuiltinJobsStmt const& node) override;
    void visit(ast::BuiltinFgStmt const& node) override;
    void visit(ast::BuiltinBgStmt const& node) override;
    void visit(ast::BuiltinWaitStmt const& node) override;
    void visit(ast::BuiltinBindStmt const& node) override;
    void visit(ast::BuiltinWhichStmt const& node) override;
    void visit(ast::OutputRedirect const& node) override;
    void visit(ast::ProgramCall const& node) override;
    void visit(ast::StructuredPipelineSourceExpr const& node) override;
    void visit(ast::DataSourceExpr const& node) override;
    void visit(ast::SubstitutionExpr const& node) override;
    void visit(ast::WhileStmt const& node) override;
    void visit(ast::ForInStmt const& node) override;
    void visit(ast::BreakStmt const& node) override;
    void visit(ast::ContinueStmt const& node) override;

    // F# style expressions and statements
    void visit(ast::CompositionExpr const& node) override;
    void visit(ast::PlaceholderLambdaExpr const& node) override;
    void visit(ast::IfExpr const& node) override;
    void visit(ast::TupleExpr const& node) override;
    void visit(ast::MutAssignStmt const& node) override;
    void visit(ast::MutAssignExpr const& node) override;
    void visit(ast::LetBindingStmt const& node) override;
    void visit(ast::LetInExpr const& node) override;
    void visit(ast::ExprStmt const& node) override;
    void visit(ast::BinaryExpr const& node) override;
    void visit(ast::UnaryExpr const& node) override;
    void visit(ast::PipelineExpr const& node) override;
    void visit(ast::ApplicationExpr const& node) override;
    void visit(ast::IdentifierExpr const& node) override;
    void visit(ast::IntLiteralExpr const& node) override;
    void visit(ast::FloatLiteralExpr const& node) override;
    void visit(ast::BoolLiteralExpr const& node) override;
    void visit(ast::SizeLiteralExpr const& node) override;
    void visit(ast::TimeSpanLiteralExpr const& node) override;
    void visit(ast::BreakExpr const& node) override;
    void visit(ast::ContinueExpr const& node) override;
    void visit(ast::ParenExpr const& node) override;
    void visit(ast::LambdaExpr const& node) override;
    void visit(ast::MatchExpr const& node) override;
    void visit(ast::ListExpr const& node) override;
    void visit(ast::ConsExpr const& node) override;
    void visit(ast::ConcatListExpr const& node) override;
    void visit(ast::ListRangeExpr const& node) override;
    void visit(ast::ListComprehensionExpr const& node) override;
    void visit(ast::ShellCommandExpr const& node) override;
    void visit(ast::SplatExpr const& node) override;
    void visit(ast::OptionExpr const& node) override;
    void visit(ast::ResultExpr const& node) override;
    void visit(ast::TryExpr const& node) override;
    void visit(ast::OptionDefaultExpr const& node) override;
    void visit(ast::TryWithExpr const& node) override;
    void visit(ast::TryFinallyExpr const& node) override;
    void visit(ast::LazyExpr const& node) override;
    void visit(ast::RefExpr const& node) override;
    void visit(ast::SeqExpr const& node) override;
    void visit(ast::FStringExpr const& node) override;
    void visit(ast::UnitExpr const& node) override;
    void visit(ast::BlockExpr const& node) override;
    void visit(ast::RecordTypeDefStmt const& node) override;
    void visit(ast::RecordExpr const& node) override;
    void visit(ast::RecordUpdateExpr const& node) override;
    void visit(ast::FieldAccessExpr const& node) override;
    void visit(ast::OptionalChainExpr const& node) override;
    void visit(ast::UnionTypeDefStmt const& node) override;
    void visit(ast::UnionConstructorExpr const& node) override;
    void visit(ast::ExecPipelineExpr const& node) override;

    // Module system
    void visit(ast::ImportStmt const& node) override;
    void visit(ast::OpenStmt const& node) override;
    void visit(ast::ModuleDeclStmt const& node) override;

    /// Generates a call to a module function by temporarily registering all module functions
    /// and value bindings into scope, then calling generateFSharpCall.
    ///
    /// @param descriptor  Module descriptor containing functions and value bindings.
    /// @param moduleName  Module name for value alloca lookup.
    /// @param memberName  Function name within the module.
    /// @param argExprs    Argument expressions to evaluate and pass.
    void generateModuleFunctionCall(ModuleDescriptor const* descriptor,
                                    std::string const& moduleName,
                                    std::string const& memberName,
                                    std::vector<ast::Expr const*> const& argExprs);

    /// Codegens a module's value bindings once and stores them in allocas.
    /// Skips private bindings. No-op if already evaluated for this module.
    ///
    /// @param descriptor  Module descriptor with value bindings.
    /// @param moduleName  Key for the _moduleValueAllocas map.
    /// @param force       If true, always evaluate (even if already present).
    void codegenModuleValueBindings(ModuleDescriptor const* descriptor,
                                    std::string const& moduleName,
                                    bool force = false);

    /// Generates code for an arithmetic expression, returning an integer value.
    CoreVM::Value* codegenArith(ast::ArithExpr const* expr);

    /// True if @p value is already a 0/1 boolean truth value: either a Boolean, or a Void
    /// value annotated Boolean (e.g. a record field access, whose IR type is always Void).
    [[nodiscard]] bool isAlreadyBooleanValue(CoreVM::Value* value) const;

    /// Converts a value to a boolean truth value for conditional branching.
    /// Boolean values (and Void values annotated Boolean, e.g. record field access) are
    /// returned as-is; other types yield true when non-zero / non-empty.
    CoreVM::Value* toBool(CoreVM::Value* value);

    /// Treats @p value as a command exit code: success (0) maps to true. Used by shell
    /// `&&`/`||` (LogicalAndStmt/LogicalOrStmt), which chain on exit status rather than
    /// value truthiness, so it is the inverse of toBool for the numeric case.
    CoreVM::Value* exitCodeToSuccess(CoreVM::Value* value);

    /// Checks if any expression in the list contains a runtime-evaluated expression.
    [[nodiscard]] static bool containsRuntimeExpr(std::vector<std::unique_ptr<ast::Expr>> const& expressions);

    std::vector<CoreVM::Constant*> createConstantArray(
        std::vector<std::unique_ptr<ast::Expr>> const& expressions);

    /// Builds command arguments using the command builder builtins.
    void buildCommandArgs(std::string const& programName,
                          std::vector<std::unique_ptr<ast::Expr>> const& args);

    /// Builds command arguments using a runtime-evaluated program name expression.
    void buildCommandArgs(CoreVM::Value* programNameValue,
                          std::vector<std::unique_ptr<ast::Expr>> const& args);

    /// Environment block of the `&` command being generated.
    struct EnvOverlayValues
    {
        /// Each variable name with the string-typed storage holding its evaluated value.
        std::vector<std::pair<std::string, CoreVM::Value*>> bindings;
        /// True when the `&` command is a single program call (no pipeline, no `&&`/`||`): the
        /// runtime then rejects the block when that call turns out to run inside the shell.
        bool soleProgramCall = false;
    };

    /// Generates the body of a shell command expression (capture or passthrough).
    void generateShellCommand(ast::ShellCommandExpr const& node);

    /// Evaluates an environment block once, left to right, into string storage.
    /// @return The evaluated bindings, or std::nullopt after reporting an error.
    std::optional<EnvOverlayValues> evaluateEnvironmentBlock(std::vector<ast::EnvBinding> const& bindings);

    /// Emits one `internal.env_overlay_add` per binding, then `internal.env_overlay_sole` for a
    /// single program call; emits nothing for an empty overlay.
    /// Called immediately before the call that spawns a program.
    void emitEnvOverlayAdd(EnvOverlayValues const& overlay);

    /// Emits `internal.env_overlay_clear` when @p overlay is non-empty.
    /// Called immediately after the call that spawns a program.
    void emitEnvOverlayClear(EnvOverlayValues const& overlay);

    /// Executes the built command (non-piped version).
    CoreVM::Value* execBuiltCommand();

    /// Executes the built command (piped version).
    CoreVM::Value* execBuiltCommandPiped(bool lastInChain);

    /// Executes the built command in the background (job control).
    CoreVM::Value* execBuiltCommandPipedBackground(std::string const& programName,
                                                   std::vector<std::unique_ptr<ast::Expr>> const& args);

    /// Generates IR for builtin print/println call.
    /// @param argument The string expression to print
    /// @param appendNewline If true, appends newline after printing (println)
    void generatePrintCall(ast::Expr const* argument, bool appendNewline);

    /// Converts a value to string type for printing.
    /// Handles Number, Float, Boolean, Void/Object, and String types.
    /// @return String-typed value, or nullptr on unsupported types.
    CoreVM::Value* convertToString(CoreVM::Value* value, std::string_view label);

    /// Whether @p value, generated from @p expr, is a compound value (list, option, tuple, record,
    /// ...) that has no single string form and so cannot become an environment variable. Shared by
    /// `let export` and environment blocks (`& { NAME = value } cmd`); decided by the expression's
    /// shape and by the value's inferred type.
    /// @return A hint on how to make the value a scalar, or std::nullopt when it is one.
    [[nodiscard]] std::optional<std::string_view> compoundEnvironmentValueHint(ast::Expr const& expr,
                                                                               CoreVM::Value* value) const;

    /// Ensures a value is String-typed for use in exec commands.
    ///
    /// For values that are already String-typed, returns them directly.
    /// For values with non-String IR types (Object/Void from pattern matching)
    /// that are strings at runtime, reinterprets via typed alloca store/load.
    /// This avoids convertToString's N2S fallback which corrupts string pointers.
    CoreVM::Value* ensureString(CoreVM::Value* value, std::string_view label);

    /// Emits IR to export a variable's current value as a shell environment variable.
    /// Loads the value from @p storage, converts to string, and calls the export callback.
    void emitExportVariable(CoreVM::Value* storage, std::string const& name);

    /// Tries to generate IR for a builtin function call (string_length, etc.).
    /// @return true if the name matched a builtin and code was generated
    bool tryGenerateBuiltinCall(std::string const& name, std::vector<ast::Expr const*> const& argExprs);

    /// Dispatches a data-driven builtin call from the registry.
    /// @param entry The builtin that is called.
    /// @param args Its arguments, in source order.
    /// @return The callback to call for these arguments; nothing if one is a text where a list is needed,
    ///         which is then reported.
    [[nodiscard]] std::optional<std::string_view> callbackFor(BuiltinCallEntry const& entry,
                                                              std::span<CoreVM::Value* const> args);

    /// Evaluates args, calls the callback, annotates the result.
    /// @return true if dispatched successfully
    bool dispatchBuiltinCall(BuiltinCallEntry const& entry, std::vector<ast::Expr const*> const& argExprs);

    /// Dispatches a data-driven builtin in pipeline context (value already evaluated).
    /// @return true if dispatched successfully
    bool dispatchPipelineBuiltin(BuiltinCallEntry const& entry, CoreVM::Value* value);

    /// Applies result annotations from a registry entry to _result.
    void applyBuiltinAnnotations(BuiltinCallEntry const& entry, CoreVM::Value* sourceArg);

    /// Tries to generate IR for a built-in property access on collection types.
    /// Dispatches on the object's type ID and field name to emit the appropriate IR.
    /// @param obj The object value being accessed
    /// @param fieldName The property name (e.g., "length", "isSome")
    /// @return true if the property was handled, false if not a known built-in property
    bool tryGenerateBuiltinPropertyAccess(CoreVM::Value* obj, std::string const& fieldName);

    /// @brief Tries to generate a call to a native runtime function by name.
    /// @param name The function name to look up in the runtime.
    /// @param args Already-codegen'd argument values.
    /// @return true if a matching native function was found and the call was generated.
    bool tryGenerateNativeCall(std::string const& name, std::vector<CoreVM::Value*> const& args);

    std::vector<CoreVM::Constant*> createCallArgs(std::vector<std::unique_ptr<ast::Expr>> const& args);

    std::vector<CoreVM::Constant*> createCallArgs(std::string const& programName,
                                                  std::vector<std::unique_ptr<ast::Expr>> const& args);

    // Loop context management for break/continue
    struct LoopContext
    {
        CoreVM::BasicBlock* continueTarget = nullptr;
        CoreVM::BasicBlock* breakTarget = nullptr;
    };

    void pushLoopContext(CoreVM::BasicBlock* continueTarget, CoreVM::BasicBlock* breakTarget);
    void popLoopContext();
    [[nodiscard]] LoopContext* getLoopContext(int levels = 1);

    // Function context management for return
    void pushFunctionContext();
    void popFunctionContext();
    [[nodiscard]] bool inFunction() const;

    // Helper for dynamic type comparison
    [[nodiscard]] static bool needsDynamicCompare(CoreVM::Value* lhs, CoreVM::Value* rhs);

    // F# variable scope management (delegated to ScopeManager)
    void pushFSharpScope();
    void popFSharpScope();
    void bindFSharpVariable(std::string const& name,
                            CoreVM::Value* value,
                            bool isMutable = false,
                            bool isExported = false,
                            std::optional<SourceLocationRange> location = std::nullopt);
    void bindFSharpObjectVariable(std::string const& name,
                                  CoreVM::AllocaInstr* storage,
                                  bool isMutable = false,
                                  std::optional<SourceLocationRange> location = std::nullopt,
                                  bool isRefCell = false);
    [[nodiscard]] CoreVM::Value* lookupFSharpVariable(std::string const& name) const;
    [[nodiscard]] BindingInfo const* lookupFSharpBinding(std::string const& name) const;

    /// Walks the scope chain looking for a function reference mapping for @p name.
    /// Returns the actual function name if found, or std::nullopt.
    [[nodiscard]] std::optional<std::string> lookupFSharpFunctionRef(std::string const& name) const;

    /// Describes whether a function produces a displayable result or unit (side-effect only).
    enum class ResultKind : uint8_t
    {
        Value, ///< Function produces a displayable result.
        Unit,  ///< Function produces unit (side-effect only, no auto-display).
    };

    // F# function management
    struct FSharpFunction
    {
        std::vector<std::string> parameters;                ///< Parameter names in order
        std::vector<std::optional<TypePtr>> parameterTypes; ///< Type annotations (parallel to parameters)
        std::optional<TypePtr> returnType;                  ///< Optional return type annotation
        ast::Expr const* body = nullptr;                    ///< Function body expression (for inlining)
        ReturnKind returnKind = ReturnKind::Plain;          ///< Whether function returns Result/Option type
        ast::Recursion recursion = ast::Recursion::None;    ///< Whether function is declared with `let rec`
        ast::ShellCaptureMode captureMode = ast::ShellCaptureMode::Capture; ///< Shell I/O capture mode
        bool hasVariadicParam = false; ///< True if last param is variadic (...args)
        /// Names of all functions in the mutual recursion group (empty for non-mutual).
        std::vector<std::string> mutualGroup;
        /// Captured variable bindings from the enclosing scope at function creation time.
        /// Maps variable names to their storage (entry-block allocas).
        std::unordered_map<std::string, CoreVM::Value*> capturedBindings;
        /// Tracks which captured bindings are mutable (for correct rebinding inside function bodies).
        std::unordered_set<std::string> capturedMutables;
        /// Deterministic ordering of captured variable names for function compilation.
        /// Populated by compileFunctionBody; used at both definition and call sites.
        std::vector<std::string> captureOrder;
        /// Maps captured variable names to source function names (HOF support).
        /// Preserves function reference info through closures and partial application.
        std::unordered_map<std::string, std::string> capturedFunctionRefs;
        /// Pre-compiled IR function (set when closure-based compilation is active).
        /// When non-null, calls emit FunctionCallInstr instead of AST inlining.
        CoreVM::IRFunction* compiledFunction = nullptr;
        /// IR return type of the compiled function body (valid when compiledFunction != nullptr).
        CoreVM::LiteralType compiledReturnType = CoreVM::LiteralType::Void;
        /// Type annotations from the compiled function's return value (valid when compiledFunction !=
        /// nullptr). These are propagated to the call result so that convertToString can dispatch correctly.
        std::optional<CoreVM::LiteralType> compiledReturnInnerType;
        std::optional<uint16_t> compiledReturnObjectTypeId;
        std::optional<uint16_t> compiledReturnListElementTypeId;
        std::optional<CoreVM::LiteralType> compiledReturnListElementLiteralType;
        /// Builtin higher-order function marker. Empty = normal function,
        /// otherwise "map"/"filter"/"fold"/"reduce"/"reverse".
        std::string builtinHOF;
        /// Whether this function produces a displayable result or unit (side-effect only).
        ResultKind resultKind = ResultKind::Value;
        /// Source location of the function definition (for unused parameter diagnostics).
        std::optional<SourceLocationRange> definitionLocation;

        size_t arity() const { return parameters.size(); }
    };

    void registerFSharpFunction(std::string const& name, FSharpFunction func);
    [[nodiscard]] FSharpFunction const* lookupFSharpFunction(std::string const& name) const;

    /// Converts a PersistedFunction to an FSharpFunction (without captured bindings).
    [[nodiscard]] static FSharpFunction toFSharpFunction(
        FSharpPersistentState::PersistedFunction const& persisted);

    /// Registers a module's product types, sum types, and constructors into the IR program
    /// and semantic analyzer.
    void registerModuleTypes(ModuleDescriptor const* descriptor);

    /// Registers a module's functions for dot-completion (Module.member) in the persistent state.
    void registerModuleCompletion(ModuleDescriptor const* descriptor, std::string const& moduleName);

    // F# function call dispatch helpers (extracted from visit(ApplicationExpr))

    /// Generates IR for a partial application (under-saturated call).
    /// Creates a new lambda capturing the supplied arguments.
    void generatePartialApplication(FSharpFunction const* func,
                                    std::string const& funcName,
                                    std::vector<CoreVM::Value*> const& args);

    /// Generates IR for a mutual-recursive function call using dispatch-loop optimization.
    void generateMutualRecursiveCall(FSharpFunction const* func,
                                     std::string const& funcName,
                                     std::vector<CoreVM::Value*> const& args);

    /// Generates IR for a self-recursive function call using loop-based tail-call optimization.
    void generateRecursiveCall(FSharpFunction const* func,
                               std::string const& funcName,
                               std::vector<CoreVM::Value*> const& args);

    /// Generates IR for a non-recursive function call by inlining the function body.
    void generateFSharpCall(FSharpFunction const* func,
                            std::string const& funcName,
                            std::vector<CoreVM::Value*> const& args);

    /// Dispatches a builtin higher-order function call to the appropriate IR generator.
    void generateBuiltinHOFCall(FSharpFunction const* func,
                                std::string const& funcName,
                                std::vector<CoreVM::Value*> const& args);

    /// Applies a HOF's function argument to the given args, dispatching via IUCALL for Callable
    /// parameters or falling back to generateFSharpCall for statically known functions.
    /// @param expectedReturnType If set, cast the indirect call result to this type (needed
    ///        because IUCALL returns Void, but toBool/convertToString dispatch on IR type).
    void applyHOFFunction(std::string const& funcParamName,
                          FSharpFunction const* func,
                          std::string const& funcName,
                          std::vector<CoreVM::Value*> const& args,
                          std::string const& label,
                          std::optional<CoreVM::LiteralType> expectedReturnType = std::nullopt);

    /// Generates IR for `map f xs` — applies f to each element, returns new list.
    void generateMapIR(std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `filter pred xs` — keeps elements where pred returns true.
    void generateFilterIR(std::string const& predParamName, CoreVM::Value* listValue);

    /// Generates IR for `fold init f xs` — left fold over list with initial accumulator.
    void generateFoldIR(CoreVM::Value* initValue, std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `reduce f xs` — fold without initial value, returns Option.
    void generateReduceIR(std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `reverse xs` — reverses a list.
    void generateReverseIR(CoreVM::Value* listValue);

    /// Generates IR for `find pred xs` — returns first element matching predicate as Option.
    void generateFindIR(std::string const& predParamName, CoreVM::Value* listValue);

    /// Generates IR for `exists pred xs` — returns true if any element matches predicate.
    void generateExistsIR(std::string const& predParamName, CoreVM::Value* listValue);

    /// Generates IR for `forall pred xs` — returns true if all elements match predicate.
    void generateForallIR(std::string const& predParamName, CoreVM::Value* listValue);

    /// Generates IR for `each f xs` — applies function to each element for side effects, returns unit.
    void generateEachIR(std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `take n xs` — returns first n elements of list.
    void generateTakeIR(CoreVM::Value* countValue, CoreVM::Value* listValue);

    /// Generates IR for `drop n xs` — skips first n elements, returns rest.
    void generateDropIR(CoreVM::Value* countValue, CoreVM::Value* listValue);

    /// Generates IR for `zip xs ys` — pairs elements from two lists into tuple list.
    void generateZipIR(CoreVM::Value* listA, CoreVM::Value* listB);

    /// Generates IR for `flatten xss` — concatenates a list of lists into a single list.
    void generateFlattenIR(CoreVM::Value* listOfLists);

    /// Generates IR for `sortBy f xs` — sorts list by key extracted via function.
    void generateSortByIR(std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `groupBy f xs` — groups list elements by key extracted via function.
    void generateGroupByIR(std::string const& funcParamName, CoreVM::Value* listValue);

    /// Generates IR for `sort xs` — sorts a list of comparable elements numerically.
    void generateSortIR(CoreVM::Value* listValue);

    /// Generates IR for `distinct xs` — removes duplicate elements from list.
    void generateDistinctIR(CoreVM::Value* listValue);

    // Seq-aware HOF variants

    /// Generates IR for `take n seq` — returns first n elements as a list (forces lazy tails).
    void generateSeqTakeIR(CoreVM::Value* countValue, CoreVM::Value* seqValue);

    /// Generates IR for `each f seq` — applies function to each element for side effects (forces lazy tails).
    void generateSeqEachIR(std::string const& funcParamName, CoreVM::Value* seqValue);

    /// Generates IR for `toList seq` — forces entire lazy sequence into a list.
    void generateToListIR(CoreVM::Value* seqValue);

    // Option combinators: Option.map, Option.bind, Option.defaultValue

    /// Resolves a function argument expression (identifier or lambda) to a function reference.
    struct ResolvedFunction
    {
        FSharpFunction const* func = nullptr;
        std::string name;
    };

    [[nodiscard]] std::optional<ResolvedFunction> resolveFunctionArgument(ast::Expr const* expr);

    /// Dispatches module-qualified Option.{map,bind,defaultValue} calls.
    /// @return true if the method was recognized and code generated.
    bool tryGenerateOptionCall(std::string const& methodName, std::vector<ast::Expr const*> const& argExprs);

    /// Dispatches method-style opt.{map,bind,defaultValue} calls.
    /// @return true if the method was recognized and code generated.
    bool tryGenerateOptionMethodCall(std::string const& methodName,
                                     ast::Expr const* objectExpr,
                                     std::vector<ast::Expr const*> const& argExprs);

    /// Generates IR for `Option.map f opt` from argument expressions.
    void generateOptionMap(std::vector<ast::Expr const*> const& argExprs);

    /// Generates IR for `Option.map` with a pre-evaluated option value.
    void generateOptionMapWithValue(ast::Expr const* funcExpr, CoreVM::Value* optionValue);

    /// Generates IR for `Option.bind f opt` from argument expressions.
    void generateOptionBind(std::vector<ast::Expr const*> const& argExprs);

    /// Generates IR for `Option.bind` with a pre-evaluated option value.
    void generateOptionBindWithValue(ast::Expr const* funcExpr, CoreVM::Value* optionValue);

    /// Generates IR for `Option.defaultValue def opt` from argument expressions.
    void generateOptionDefaultValue(std::vector<ast::Expr const*> const& argExprs);

    /// Generates IR for `Option.defaultValue` with a pre-evaluated option value.
    void generateOptionDefaultValueWithValue(ast::Expr const* defaultExpr, CoreVM::Value* optionValue);

    /// Compiles a function definition as a separate IRFunction for closure-based calls.
    /// Sets func->compiledFunction to the new function on success.
    void compileFunctionBody(std::string const& name, FSharpFunction& func);

    /// Attempts to produce a LiteralType::Function-typed IR value for an expression
    /// that references a user-defined F# function. Used at property-assignment sites
    /// where the property has a setter overload accepting Function (e.g. `shell_prompt_indicator`).
    ///
    /// Handles two RHS shapes:
    ///   - Lambda literal: `fun () -> <body>` (registers the lambda, then emits a function ref).
    ///   - Identifier:     `myFn` (already-named F# function; emits a function ref).
    ///
    /// Returns nullptr if the expression is not a function reference, or if the referenced
    /// function cannot be compiled (e.g. free parameters without type annotations). Callers
    /// should fall back to the normal codegen path in that case.
    CoreVM::Value* tryEmitFunctionRef(ast::Expr const& value);

    /// Maps a high-level TypePtr to the corresponding CoreVM::LiteralType for validation.
    [[nodiscard]] static std::optional<CoreVM::LiteralType> mapTypeToLiteralType(TypePtr const& type);

    /// Validates that a value's IR type matches the given type annotation.
    /// Reports a type error on mismatch.
    /// @return true if types match or no annotation given, false on mismatch.
    bool validateTypeAnnotation(TypePtr const& annotated, CoreVM::Value* value, std::string_view context);

    /// Extracts parameter names and type annotations from TypedParameter vectors
    /// into the FSharpFunction fields.
    static void extractTypedParameters(std::vector<ast::TypedParameter> const& typedParams,
                                       FSharpFunction& func);

    /// Returns true if the expression produces a unit (void) result that should not be auto-displayed.
    [[nodiscard]] bool isUnitProducingExpr(ast::Expr const* expr) const;

    /// Returns true if the expression is a F# function call that produces a non-unit return value.
    /// Used for discarded return value detection.
    [[nodiscard]] bool isFSharpExprWithReturnValue(ast::Expr const* expr) const;

    /// Implementation helper for isUnitProducingExpr with cycle detection for recursive functions.
    [[nodiscard]] bool isUnitProducingExprImpl(ast::Expr const* expr,
                                               std::unordered_set<std::string>& visited) const;

    /// Analyzes a function body to determine if it returns Result, Option, or plain type.
    [[nodiscard]] ReturnKind determineReturnKind(ast::Expr const* body) const;

    /// Checks if any sub-expression within the given expression is a TryExpr.
    /// Does NOT recurse into lambda bodies (separate functions).
    [[nodiscard]] bool containsTryExpr(ast::Expr const* body) const;

    /// Checks if the body's final expression needs auto-wrapping in Result/Option.
    [[nodiscard]] bool needsAutoWrap(ast::Expr const* body) const;

    /// Emits IR to wrap a raw value in a Result (Ok) or Option (Some) object.
    CoreVM::Value* wrapInResultOrOption(CoreVM::Value* value, ReturnKind kind);

    /// Collects free variables referenced in @p body that are not in @p boundNames
    /// and are currently accessible in the F# variable scope chain.
    /// Delegates AST analysis to collectFreeVariableNames() and maps names to storage.
    [[nodiscard]] std::unordered_map<std::string, CoreVM::Value*> collectFreeVariables(
        ast::Expr const* body, std::vector<std::string> const& boundNames) const;

    /// Populates `func.capturedMutables` from the current scope's binding info.
    void collectCapturedMutables(FSharpFunction& func) const;

    // F# function context for error propagation (? operator)
    // Tracks return block and storage for early returns from try expressions
    struct FSharpFunctionContext
    {
        CoreVM::BasicBlock* returnBlock = nullptr;    ///< Block to jump to on error propagation
        CoreVM::AllocaInstr* returnStorage = nullptr; ///< Storage for the return value
        ReturnKind returnKind = ReturnKind::Plain;    ///< Whether function returns Result/Option
    };

    void pushFSharpFunctionContext(CoreVM::BasicBlock* returnBlock,
                                   CoreVM::AllocaInstr* returnStorage,
                                   ReturnKind returnKind);
    void popFSharpFunctionContext();
    [[nodiscard]] FSharpFunctionContext* currentFSharpFunctionContext();

    // IR emit helpers for container types with type tag slots.
    // Each emits ObjAlloc → ObjSetTag → ObjSetSlot(payload) → ObjSetSlot(type tag).

    /// Emits one nesting level of a list comprehension (forward phase).
    /// All levels share the same accumulator for flat output.
    /// Creates blocks inline after source codegen to preserve execution order.
    void emitComprehensionLevel(ast::ListComprehensionExpr const& node,
                                CoreVM::AllocaInstr* accStorage,
                                CoreVM::BasicBlock* doneBlock,
                                int level = 0);

    /// Emits IR for an empty sequence (tag=0).
    CoreVM::Value* emitSeqEmpty(std::string_view label);

    /// Emits IR for a Seq Cons cell (head + lazyTail) with tag=1.
    CoreVM::Value* emitSeqCons(CoreVM::Value* head, CoreVM::Value* lazyTail, std::string_view label);

    /// Emits IR for an empty (Nil) list with the given element type tag.
    CoreVM::Value* emitNilList(CoreVM::LiteralType elemType, std::string_view label);

    /// Emits IR for a Cons cell (head :: tail) with the given element type tag.
    CoreVM::Value* emitListCons(CoreVM::Value* head,
                                CoreVM::Value* tail,
                                CoreVM::LiteralType elemType,
                                std::string_view label);

    /// Emits IR for a Some(value) option with the given inner type tag.
    CoreVM::Value* emitSomeOption(CoreVM::Value* value,
                                  CoreVM::LiteralType innerType,
                                  std::string_view label);

    /// Emits IR for a None option.
    CoreVM::Value* emitNoneOption(std::string_view label);

    /// Emits IR for a ref cell wrapping the given value.
    CoreVM::Value* emitRefCell(CoreVM::Value* value, CoreVM::LiteralType innerType, std::string_view label);

    /// Emits IR to mutate a ref cell's contents and trigger the write barrier.
    void emitRefCellMutate(BindingInfo const* binding, CoreVM::Value* newValue);

    /// Emits IR for an Ok(value) result with the given inner type tag.
    CoreVM::Value* emitOkResult(CoreVM::Value* value, CoreVM::LiteralType innerType, std::string_view label);

    /// Emits IR for an Error(value) result with the given inner type tag.
    CoreVM::Value* emitErrorResult(CoreVM::Value* value,
                                   CoreVM::LiteralType innerType,
                                   std::string_view label);

    /// Emits IR for a Tuple2 with packed type tags in slot 2.
    /// When customTypeId is non-zero, uses it for ObjAlloc instead of BuiltinTypeId::Tuple2.
    CoreVM::Value* emitTuple2(CoreVM::Value* fst,
                              CoreVM::Value* snd,
                              CoreVM::LiteralType fstType,
                              CoreVM::LiteralType sndType,
                              std::string_view label,
                              uint16_t customTypeId = 0);

    /// Emits IR for a Tuple3 with packed type tags in slot 3.
    /// When customTypeId is non-zero, uses it for ObjAlloc instead of BuiltinTypeId::Tuple3.
    CoreVM::Value* emitTuple3(CoreVM::Value* e0,
                              CoreVM::Value* e1,
                              CoreVM::Value* e2,
                              CoreVM::LiteralType t0,
                              CoreVM::LiteralType t1,
                              CoreVM::LiteralType t2,
                              std::string_view label,
                              uint16_t customTypeId = 0);

    /// Creates an alloca in the entry block of the current function.
    /// This ensures allocas are always at the beginning, which is required
    /// for proper stack tracking in the TargetCodeGenerator.
    CoreVM::AllocaInstr* createAllocaInEntryBlock(CoreVM::LiteralType type, std::string const& name);

    CoreVM::IRBuilder _builder;
    CoreVM::diagnostics::Report& _report;
    CoreVM::Runtime& _runtime;
    bool _hasErrors = false;
    CoreVM::Value* _result = nullptr;
    CoreVM::Signature _processCallSignature;

    ast::ShellCaptureMode _shellCommandCaptureMode = ast::ShellCaptureMode::Capture;

    /// Environment block of the enclosing `&` command. A program call takes it at entry, so
    /// commands nested in its arguments (substitutions, nested `&`) never see it.
    EnvOverlayValues _envOverlay;

    std::vector<LoopContext> _loopStack;
    int _functionDepth = 0;

    // F# scope management is delegated to _sema.scopes()

    // F# function table (name -> function metadata)
    std::unordered_map<std::string, FSharpFunction> _fsharpFunctions;

    /// Property definition with get/set accessor AST pointers for inline codegen.
    struct FSharpProperty
    {
        ast::PropertyAccessor const* getter = nullptr; ///< Getter body (for read access)
        ast::PropertyAccessor const* setter = nullptr; ///< Setter body (for write access)
    };

    /// Properties defined via `let Name with get/set ...` syntax.
    std::unordered_map<std::string, FSharpProperty> _fsharpProperties;

    // Lambda counter for generating unique anonymous function names
    size_t _lambdaCounter = 0;
    [[nodiscard]] std::string generateLambdaName();

    /// Generates a stable name for a lambda literal that must survive across REPL prompts
    /// (for example, one assigned to a builtin property's Function-typed setter). Unlike
    /// `generateLambdaName()`, the result does NOT start with the `__lambda_` prefix, so
    /// it passes the persistence filter in `IRGenerator::generate()` and ends up in
    /// `FSharpPersistentState::functions`.
    [[nodiscard]] std::string generatePromptCallbackName();

    /// Creates an FSharpFunction from a PlaceholderLambdaExpr (desugars `_` to single-parameter function).
    [[nodiscard]] FSharpFunction createFunctionFromPlaceholder(ast::PlaceholderLambdaExpr const& node);

    size_t _lazyCounter = 0;
    size_t _seqCounter = 0;

    /// Maps type IDs to dispose callback signatures for `let use` resource management.
    std::unordered_map<uint16_t, std::string> _disposeCallbacks;

    // F# function context stack for error propagation
    std::vector<FSharpFunctionContext> _fsharpFunctionContextStack;

    /// Tracks the active recursive function compilation for loop-based tail-call optimization.
    /// When set, recursive calls within the body become jumps back to the entry block.
    struct RecursiveCallContext
    {
        std::string functionName;                       ///< Name of the recursive function
        CoreVM::BasicBlock* entryBlock = nullptr;       ///< Loop entry block to jump back to
        std::vector<CoreVM::AllocaInstr*> paramAllocas; ///< Parameter storage for updating on recursion
        CoreVM::AllocaInstr* resultStorage = nullptr;   ///< Storage for the final result
        CoreVM::BasicBlock* exitBlock = nullptr;        ///< Block to continue after recursion completes
    };

    /// Tracks active mutual recursion compilation with dispatch-loop optimization.
    /// Each function in the group has its own parameter allocas; a dispatch tag
    /// selects which body to execute on each iteration.
    struct MutualRecursionContext
    {
        /// One slot per function in the mutual recursion group.
        struct FunctionSlot
        {
            std::string name;                               ///< Function name
            int dispatchIndex = 0;                          ///< Dispatch tag value for this function
            std::vector<CoreVM::AllocaInstr*> paramAllocas; ///< Parameter storage
        };

        std::vector<FunctionSlot> functions;          ///< All functions in the mutual group
        CoreVM::AllocaInstr* dispatchTag = nullptr;   ///< Dispatch tag storage (selects which body to run)
        CoreVM::BasicBlock* dispatchBlock = nullptr;  ///< Dispatch loop entry block
        CoreVM::AllocaInstr* resultStorage = nullptr; ///< Shared result storage
        CoreVM::BasicBlock* exitBlock = nullptr;      ///< Exit block after recursion completes

        /// Finds a function slot by name, or nullptr if not found.
        [[nodiscard]] FunctionSlot const* findFunction(std::string const& name) const
        {
            for (auto const& f: functions)
                if (f.name == name)
                    return &f;
            return nullptr;
        }
    };

    std::optional<RecursiveCallContext> _activeRecursion;
    std::optional<MutualRecursionContext> _activeMutualRecursion;

    /// True when the current expression being codegen'd is in tail position
    /// (i.e., its value is the function's return value). Used to decide UCALL vs UTCALL.
    bool _inTailPosition = false;

    /// The function currently being compiled by compileFunctionBody, or nullptr.
    /// Used to detect that we're inside a function body compilation (not the main function).
    CoreVM::IRFunction* _compilingFunction = nullptr;

    /// Depth counter for function body codegen (both compiled and AST-inlined).
    /// When > 0, inner bindings must not be persisted to REPL state.
    int _functionBodyDepth = 0;

    /// Value bindings created during this codegen pass, to be persisted back.
    std::vector<FSharpPersistentState::PersistedValueBinding> _newValueBindings;

    /// Names of functions defined inside compiled function bodies (inner functions).
    /// These are registered in _fsharpFunctions for body codegen but must NOT be persisted.
    std::unordered_set<std::string> _innerFunctionNames;

    /// Optional persistent state pointer for REPL sessions (not owned).
    FSharpPersistentState* _persistentState = nullptr;

    /// Modules loaded via `import` in the current session (name -> descriptor).
    /// Used for qualified access (Module.member) resolution.
    std::unordered_map<std::string, ModuleDescriptor const*> _loadedModules;

    /// Pre-evaluated module value binding allocas (module name -> binding name -> alloca).
    /// Value bindings are codegen'd once at import/module-declaration time, not on each access.
    std::unordered_map<std::string, std::unordered_map<std::string, CoreVM::AllocaInstr*>>
        _moduleValueAllocas;

    /// Result of flattening a dotted access path (e.g., `Geometry.Circle.area`).
    struct FlattenedPath
    {
        std::string modulePath; ///< e.g., "Geometry.Circle" or "Math"
        std::string memberName; ///< e.g., "area" or "square"
    };

    /// Flattens a chain of FieldAccessExpr nodes into a module path and member name.
    [[nodiscard]] static std::optional<FlattenedPath> flattenDottedPath(ast::Expr const* expr);

    /// Owns inline module descriptors when no ModuleLoader is available (e.g., in tests).
    /// Keeps the descriptors alive for the duration of IR generation.
    std::unordered_map<std::string, std::unique_ptr<ModuleDescriptor>> _ownedInlineModules;

    /// Source file path of the current compilation unit (for relative module resolution).
    std::optional<std::filesystem::path> _currentModuleSourcePath;

    /// When true, the current expression's result will be discarded (statement context).
    /// Used by MatchExpr to skip emitting the dead result load in the merge block.
    bool _discardResult = false;

    /// When true, report errors for unused let bindings, unused function parameters,
    /// and discarded return values. Disabled in REPL mode.
    bool _unusedValueDetection = false;

    /// Type inference results from the pre-pass TypeInferencer.
    /// Maps function names to their inferred parameter and return types.
    InferenceResult _inferenceResult;

    /// Applies inferred types from the TypeInferencer to a function's missing annotations.
    void applyInferredTypes(std::string const& name, FSharpFunction& func);

    /// Tracks semantic type annotations through IR values (delegated to AnnotationTracker).
    /// These thin wrappers preserve the existing call site API.
    void annotateInnerType(CoreVM::Value* val, CoreVM::LiteralType type);
    [[nodiscard]] std::optional<CoreVM::LiteralType> getInnerType(CoreVM::Value* val) const;
    void annotateObjectTypeId(CoreVM::Value* val, uint16_t typeId);
    [[nodiscard]] std::optional<uint16_t> getObjectTypeId(CoreVM::Value* val) const;
    void annotateInnerObjectTypeId(CoreVM::Value* val, uint16_t typeId);
    [[nodiscard]] std::optional<uint16_t> getInnerObjectTypeId(CoreVM::Value* val) const;
    void annotateListElementTypeId(CoreVM::Value* val, uint16_t typeId);
    [[nodiscard]] std::optional<uint16_t> getListElementTypeId(CoreVM::Value* val) const;
    void annotateListElementLiteralType(CoreVM::Value* val, CoreVM::LiteralType type);
    [[nodiscard]] std::optional<CoreVM::LiteralType> getListElementLiteralType(CoreVM::Value* val) const;
    void annotateListElementInnerType(CoreVM::Value* val, CoreVM::LiteralType type);
    [[nodiscard]] std::optional<CoreVM::LiteralType> getListElementInnerType(CoreVM::Value* val) const;
    void propagateAllAnnotations(CoreVM::Value* source, CoreVM::Value* dest);

    /// Derives and applies semantic type annotations (objectTypeId, listElementLiteralType, etc.)
    /// from a type-system TypePtr to an IR value. Used for compiled function parameters.
    void annotateParameterFromType(CoreVM::Value* storage, TypePtr const& type);

    /// Creates a Callable object for indirect function calls (IUCALL).
    /// Packages a function ID + captured variables into a product type object.
    /// @param func The function to wrap in a Callable.
    /// @param funcName The function name (for IR naming).
    /// @return The Callable object value, or nullptr on failure.
    CoreVM::Value* createCallableObject(FSharpFunction const& func, std::string const& funcName);

    /// Resolves the object type ID for a value, first checking annotations then tracing the IR chain.
    /// Needed because emitTuple2/emitTuple3 don't annotate their results.
    [[nodiscard]] std::optional<uint16_t> resolveObjectTypeId(CoreVM::Value* val) const;

    /// Determines the common literal type of a collection of values.
    /// Returns the shared type if all values have the same non-Void type, std::nullopt otherwise.
    [[nodiscard]] static std::optional<CoreVM::LiteralType> determineCommonLiteralType(
        std::span<CoreVM::Value* const> values);

    /// Tracks semantic type annotations through IR values.
    AnnotationTracker _annotations;

    /// Semantic analysis facade (type registry, builtin descriptors, scope manager).
    SemanticAnalyzer& _sema;

    /// Retains synthetic AST nodes created during desugaring (CompositionExpr, PlaceholderLambdaExpr).
    /// Keeps body pointers valid until the end of IR generation.
    std::vector<std::unique_ptr<ast::Expr>> _syntheticAST;
};

// These variadic templates are defined here (not in the .cpp) so that every
// translation unit that calls them — e.g. HOFCodegen.cpp, OptionCombinatorsCodegen.cpp —
// can instantiate them. With the definitions in IRGenerator.cpp, instantiations used only
// by other TUs were never emitted, breaking the link in builds where no test TU happened
// to force them.
template <typename... Args>
void IRGenerator::reportTypeError(std::format_string<Args...> f, Args&&... args)
{
    auto const msg = std::format(f, std::forward<Args>(args)...);
    _report.typeError(_builder.sourceLocation(), "{}", std::string_view(msg));
    _hasErrors = true;
}

template <typename... Args>
void IRGenerator::reportTypeErrorWithSuggestions(std::vector<std::string> suggestions,
                                                 std::format_string<Args...> f,
                                                 Args&&... args)
{
    auto const msg = std::format(f, std::forward<Args>(args)...);
    _report.typeErrorWithSuggestions(
        _builder.sourceLocation(), std::move(suggestions), std::nullopt, "{}", std::string_view(msg));
    _hasErrors = true;
}

} // namespace endo
