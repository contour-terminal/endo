// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Checker.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/LoweringNames.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/check/TreeUses.hpp>
#include <frontend/syntax/LostNames.hpp>

/// Who finishes a value.
using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// Writes down what happens at the end of each arm that has something to say.
class ArmWriter: public RuleWalk
{
  public:
    ArmWriter(TypedFile const& file, Ownership const& ownership): _file { file }, _ownership { ownership } {}

    [[nodiscard]] std::string write() &&
    {
        visitAll(_file.resolved.file);
        return std::move(_text);
    }

    void found(syntax::Expr const& /*expr*/, syntax::Match const& node) { add(node.arms); }

    void found(syntax::Expr const& /*expr*/, syntax::TryWith const& node) { add(node.arms); }

    void found(syntax::Stmt const& statement, syntax::For const& node)
    {
        auto const loop = _ownership.loops.find(node.pattern->id);
        if (loop == _ownership.loops.end())
            return;
        _text += std::format("{} loop:", statement.range.line);
        for (auto const& finished: loop->second)
            _text += std::format(" {}", finished.kind->finishedBy);
        _text += "\n";
    }

  private:
    void add(std::vector<syntax::Arm> const& arms)
    {
        for (auto const& arm: arms)
        {
            auto const* const end = _ownership.findArm(arm.pattern->id);
            if (end == nullptr)
                continue;
            auto names = std::map<endo::typedtree::LocalId, std::string> {};
            syntax::forEachName(*arm.pattern, [&](syntax::Pattern const& name) {
                names.emplace(std::get<LocalRef>(_file.resolved.targets.at(name.id)).local,
                              std::get<syntax::NamePattern>(name.node).name);
            });
            _text += std::format("{}:", arm.pattern->range.line);
            for (auto const& [kind, locals]: end->finishes)
            {
                _text += std::format(" {}", kind->finishedBy);
                for (auto const local: locals)
                    _text += std::format(" {}", names.at(local));
            }
            for (auto const local: end->givenOn)
                _text += std::format(" gives {}", names.at(local));
            _text += "\n";
        }
    }

    TypedFile const& _file;
    Ownership const& _ownership;
    std::string _text;
};

/// The ends of all arms, and what was reported.
struct Owned
{
    std::string arms;
    std::string text;
};

[[nodiscard]] Owned ownedIn(std::string_view source)
{
    auto const& catalogue = builtInLibrary().catalogue;
    auto names = resolvedWith(source, {}, endo::typedtree::FileKind::Script);
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = infer(std::move(names.file), catalogue, {}, diagnostics);
    auto const ownership = checkRules(file, catalogue, {}, diagnostics);
    return { .arms = ArmWriter { file, ownership }.write(),
             .text = messages({ diagnostics.all().begin(), diagnostics.all().end() }) };
}

constexpr auto Functions = std::string_view {
    "let make (n: str): result<FileHandle, str> = unreachable\n"
    "let look (h: FileHandle): i64 = unreachable\n"
    "let same x = x\n"
    "let wrap (h: FileHandle): FileHandle = h\n"
    "let f (c: bool) (o: option<FileHandle>) (hs: list<FileHandle>) (p: str) (q: str) =\n    "
};

/// Programs start with this.
constexpr auto Definitions = std::string_view {
    "let make (n: str): result<FileHandle, str> = File.open n \"r\"\n"
    "let same x = x\n"
    "let first a b = a\n"
    "let pair a b = (a, b)\n"
    "let look (h: FileHandle): bool = (File.readLine h).isOk\n"
    "let manual log = (make \"log\")?\n"
    "let current (): option<FileHandle> = Some log\n"
    "let checked (h: FileHandle): result<FileHandle, str> = if look h then Ok h else Error \"bad\"\n"
    "let kept (h: FileHandle): result<FileHandle, str> = Ok h\n"
    "let openAll (ps: list<str>): list<FileHandle> =\n"
    "    match ps with\n"
    "    | [] -> []\n"
    "    | p :: _ -> match make p with\n"
    "                | Ok h -> [h]\n"
    "                | Error _ -> []\n"
    "let rec again (n: i64): option<FileHandle> = if n > 0 then again (n - 1) else None\n"
    "let rec never (n: i64): option<FileHandle> = never n\n"
}; // Line 18 is the first one behind them.

/// A program behind the definitions, and what becomes of its values.
struct OwnerRow
{
    std::string_view source;
    std::string_view text; ///< All that is reported.
    std::string_view arms; ///< Only those from line 18 on.
};

/// Checks what each program closes and what is reported for it.
void checkOwners(std::span<OwnerRow const> rows)
{
    for (auto const& [source, text, arms]: rows)
    {
        CAPTURE(source);
        auto const found = ownedIn(std::format("{}{}", Definitions, source));
        CHECK(found.text == text);
        auto const behind = found.arms.find("14: gives h\n");
        REQUIRE(behind != std::string::npos);
        CHECK(found.arms.substr(behind + std::string_view { "14: gives h\n" }.size()) == arms);
    }
}

} // namespace

TEST_CASE("Ownership: new parts in a function type leave what it does with its parameter")
{
    namespace typedtree = endo::typedtree;
    using typedtree::FunctionType;
    using typedtree::Passing;
    auto const parts = std::array { typedtree::TypeId { 3 }, typedtree::TypeId { 4 } };
    for (auto const passing: { Passing::Look, Passing::Change, Passing::Take })
        CHECK(withParts(FunctionType { .parameter = {}, .result = {}, .passing = passing }, parts)
              == typedtree::Type {
                  FunctionType { .parameter = parts[0], .result = parts[1], .passing = passing } });
}

TEST_CASE("Ownership: what an arm finishes and what it gives on")
{
    struct Row
    {
        std::string_view body;
        std::string_view arms; ///< The first line is the sixth one.
    };

    for (auto const& [body, arms]: std::to_array<Row>({
             { .body = "match make p with\n    | Ok h -> look h\n    | Error _ -> 0",
               .arms = "7: File.close h\n" },
             { .body = "match make p with\n    | Ok h -> Ok h\n    | Error e -> Error e",
               .arms = "7: gives h\n" },
             // It belongs to a name.
             { .body = "match o with\n    | Some h -> look h\n    | None -> 0", .arms = "" },
             { .body = "match hs with\n    | h :: _ -> look h\n    | [] -> 0", .arms = "" },
             // Two alternatives, and two names.
             { .body = "match (make p, make q) with\n    | (Ok h, Error _) | (Error _, Ok h) -> look h\n"
                       "    | _ -> 0",
               .arms = "7: File.close h\n" },
             { .body = "match make p with\n    | Ok (h as k) -> look h + look k\n    | Error _ -> 0",
               .arms = "7: File.close h k\n" },
             { .body = "match make p with\n    | (Ok h) as r -> r\n    | r -> r",
               .arms = "7: gives h gives r\n" },
             // Each part of a tuple has an owner of its own.
             { .body = "match (o, make p) with\n    | (Some k, Ok h) -> look k + look h\n    | _ -> 0",
               .arms = "7: File.close h\n" },
             { .body = "match (make p, make q) with\n    | (Ok h, Ok k) -> look h + look k\n    | _ -> 0",
               .arms = "7: File.close h File.close k\n" },
             { .body =
                   "match (make p, make q) with\n    | (Ok h, Ok k) ->\n        println (look k)\n        "
                   "Some h\n    | _ -> None",
               .arms = "7: File.close k gives h\n" },
             // What an arm gave on is new for the next one.
             { .body =
                   "match (match make p with | Ok h -> Some h | Error _ -> None) with\n    | Some k -> look "
                   "k\n    | None -> 0",
               .arms = "7: File.close k\n6: gives h\n" },
             // The variable belongs to whoever gave the value.
             { .body =
                   "let g x =\n        match Some x with\n        | Some y -> 1\n        | None -> 0\n    "
                   "hs |> List.map g |> length",
               .arms = "" },
         }))
    {
        CAPTURE(body);
        auto const found = ownedIn(std::format("{}{}", Functions, body));
        CAPTURE(found.text);
        CHECK(found.arms == arms);
    }
}

TEST_CASE("Ownership: a value is followed through branches, loops and other names")
{
    constexpr auto MaybeClosed = std::string_view {
        "'h' may be closed here already -> close it in each path that does not give it out"
    };
    constexpr auto Twice =
        std::string_view { "'h' is given out twice -> only one owner can close it: give it out once" };

    struct Row
    {
        std::string_view body;     ///< Behind `| Ok h ->`.
        std::string_view expected; ///< Empty if nothing is reported.
        std::string_view arms = "7: gives h\n";
    };

    for (auto const& [body, expected, arms]: std::to_array<Row>({
             // In some path it is closed already.
             { .body = "if c then File.close h\n        Some h", .expected = MaybeClosed },
             { .body = "for _ in [1; 2] do File.close h\n        Some h", .expected = MaybeClosed },
             { .body = "while c do File.close h\n        Some h", .expected = MaybeClosed },
             { .body = "File.close h\n        Some h", .expected = MaybeClosed },
             { .body = "each (fun _ -> File.close h) [1]\n        Some h", .expected = MaybeClosed },
             { .body = "let close () = File.close h\n        close ()\n        Some h",
               .expected = MaybeClosed },
             { .body = "match h with\n        | y -> File.close y\n        Some h", .expected = MaybeClosed },
             { .body = "[h] |> each File.close\n        Some h", .expected = MaybeClosed },
             { .body = "if c then\n            File.close h\n            None\n        else Some h",
               .expected = "" },
             { .body = "if c then\n            File.close h\n            unreachable\n        Some h",
               .expected = "" },
             { .body = "File.close h\n        None", .expected = "", .arms = "7: File.close h\n" },
             // Another name for it, or for a part that is it.
             { .body = "match h with\n        | y -> Some y", .expected = "" },
             { .body = "match Some h with\n        | Some y -> Some y\n        | None -> None",
               .expected = "is closed at the end of this arm -> write 'File.close h'",
               .arms = "7: File.close h\n" },
             { .body = "match (h, 1) with\n        | (y, _) -> Some y", .expected = "" },
             { .body = "match h with\n        | y -> if c then Some y else None",
               .expected = "'h' is closed at the end of this arm",
               .arms = "7: File.close h\n" },
             { .body = "match (o, h) with\n        | (Some y, _) -> Some y\n        | _ -> None",
               .expected = "",
               .arms = "7: File.close h\n" },
             // Twice.
             { .body = "Some (h, h)", .expected = Twice },
             { .body = "Some [h; h]", .expected = Twice },
             { .body = "match h with\n        | y -> Some (h, y)", .expected = Twice },
             { .body = "Some (if c then h else h)", .expected = "" },
             { .body = "Some (h, look h)", .expected = "" },
             // Through a function.
             { .body = "Some (same h)", .expected = "" },
             { .body = "h |> same |> Some", .expected = "" },
             { .body = "Some (wrap h)", .expected = "" },
             { .body = "Some (look h)", .expected = "", .arms = "7: File.close h\n" },
             // What a loop leaves is not the arm.
             { .body = "for _ in [1] do break\n        Some h", .expected = "" },
         }))
    {
        CAPTURE(body);
        auto const found = ownedIn(std::format(
            "{}match make p with\n    | Ok h ->\n        {}\n    | Error _ -> None", Functions, body));
        CAPTURE(found.text);
        CHECK(found.text.contains(expected));
        CHECK(std::ranges::count(found.text, '\n') == (expected.empty() ? 0 : 1));
        CHECK(found.arms == arms);
    }
}

TEST_CASE("Ownership: a value is followed through what holds it")
{
    struct Row
    {
        std::string_view body;
        std::string_view expected;
        std::string_view arms;
    };

    for (auto const& [body, expected, arms]: std::to_array<Row>({
             // `.1` is another part.
             { .body = "match (make p, make q) with\n    | (Ok x, Error _) as r -> Some r.1\n    | _ -> None",
               .expected = "",
               .arms = "7: File.close x\n" },
             { .body = "match (make p, 1) with\n    | (Ok x, _) as r -> Some r.snd\n    | _ -> None",
               .expected = "",
               .arms = "7: File.close x\n" },
             { .body = "match make p with\n    | Ok h -> (h, h)\n    | Error _ -> unreachable",
               .expected = "7:19 'h' is given out twice",
               .arms = "7: gives h\n" },
             { .body = "match make p with\n    | Ok h -> [h; h]\n    | Error _ -> []",
               .expected = "7:19 'h' is given out twice",
               .arms = "7: gives h\n" },
             { .body = "match last hs with\n    | Some h -> look h\n    | None -> 0",
               .expected = "",
               .arms = "" },
             // A function that is passed on can make the value, or give one that belongs to a name.
             { .body =
                   "match Option.map (fun p -> File.open p \"r\") (Some p) with\n    | Some (Ok h) -> look "
                   "h\n    | _ -> 0",
               .expected = "",
               .arms = "7: File.close h\n" },
             { .body =
                   "match Option.map (fun _ -> o) (Some p) with\n    | Some (Some h) -> look h\n    | _ -> "
                   "0",
               .expected = "",
               .arms = "" },
             { .body = "match Option.map (fun p -> if c then make p else Ok hs[0]) (Some p) with\n    | Some "
                       "(Ok h) -> look h\n    | _ -> 0",
               .expected = "7:16 nobody is known to close 'h' -> if it is yours, close it",
               .arms = "" },
             // Another name gave it on, so it is new for what is around it.
             { .body =
                   "match (match make p with | Ok h -> (match h with | y -> Some y) | Error _ -> None) with"
                   "\n    | Some k -> look k\n    | None -> 0",
               .expected = "",
               .arms = "7: File.close k\n6: gives h\n" },
             // The block closes it under every name.
             { .body = "let use f = (File.open p \"r\")?\n    match f with\n    | y -> Ok y",
               .expected = "8:15 'f' is closed at the end of this block",
               .arms = "" },
             { .body = "let use f = (File.open p \"r\")?\n    Ok (same f)",
               .expected = "7:14 'f' is closed at the end of this block",
               .arms = "" },
             // Only an arm that closes something cannot have a `yield`.
             { .body =
                   "seq {\n        match hs.head with\n        | Some h -> yield look h\n        | None -> "
                   "()\n    }",
               .expected = "",
               .arms = "" },
             { .body =
                   "seq {\n        match make p with\n        | Ok h -> yield look h\n        | Error _ -> "
                   "()\n    }",
               .expected = "8:19 'yield' cannot stand in an arm that closes a value",
               .arms = "8: File.close h\n" },
         }))
    {
        CAPTURE(body);
        auto const found = ownedIn(std::format("{}{}", Functions, body));
        CAPTURE(found.text);
        CHECK(found.text.starts_with(expected));
        CHECK(std::ranges::count(found.text, '\n') == (expected.empty() ? 0 : 1));
        CHECK(found.arms == arms);
    }
}

TEST_CASE("Ownership: whoever is not sure never closes a value, but warns")
{
    checkOwners(std::to_array<OwnerRow>({
        // The most common forms.
        { .source = "let f (p: str): bool =\n    match File.open p \"r\" with\n    | Ok h -> look h\n"
                    "    | Error _ -> false\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): result<bool, str> =\n    let use h = (File.open p \"r\")?\n"
                    "    Ok (look h)\n",
          .text = "",
          .arms = "" },
        { .source = "let f (p: str): bool =\n    match make p with\n    | Ok h -> look h\n"
                    "    | Error _ -> false\n",
          .text = "",
          .arms = "20: File.close h\n" },
        // The result belongs to a name outside.
        { .source = "let f (): bool =\n    match current () with\n    | Some h -> look h\n"
                    "    | None -> false\n",
          .text = "",
          .arms = "" },
        { .source = "let f (g: FileHandle): bool =\n    let get () = Some g\n    match get () with\n"
                    "    | Some h -> look h\n    | None -> false\n",
          .text = "",
          .arms = "" },
        { .source = "let f (g: FileHandle): bool =\n    let get = pair g\n    match get 1 with\n"
                    "    | (h, _) -> look h\n",
          .text = "",
          .arms = "" },
        { .source = "let f (g: FileHandle): bool =\n    let pick _ = g\n    match map pick [1] with\n"
                    "    | h :: _ -> look h\n    | [] -> false\n",
          .text = "",
          .arms = "" },
        // Another function gives on what it is given.
        { .source = "let f (h: FileHandle): bool =\n    match checked h with\n    | Ok k -> look k\n"
                    "    | Error _ -> false\n",
          .text = "",
          .arms = "" },
        { .source = "let f (p: str): result<FileHandle, str> =\n    match make p with\n    | Ok h ->\n"
                    "        match kept h with\n        | Ok k -> Ok k\n        | Error e -> Error e\n"
                    "    | Error e -> Error e\n",
          .text = "22:22 'h' is closed at the end of this arm -> write 'File.close h' in each path that "
                  "does not give it out\n",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): option<FileHandle> =\n    match make p with\n    | Ok h ->\n"
                    "        match same h with\n        | k -> Some k\n    | Error _ -> None\n",
          .text = "",
          .arms = "20: gives h\n" },
        // A function that is passed on gives it, nobody knows how often.
        { .source = "let f (p: str): list<(i64, FileHandle)> =\n    match make p with\n"
                    "    | Ok h -> [1; 2] |> map (fun n -> (n, h))\n    | Error _ -> []\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): option<FileHandle> =\n    match make p with\n"
                    "    | Ok h -> Some 1 |> Option.map (fun _ -> h)\n    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): option<(i64, FileHandle)> =\n    match make p with\n"
                    "    | Ok h -> Some h |> Option.map (fun k -> (1, k))\n    | Error _ -> None\n",
          .text = "",
          .arms = "20: gives h\n" },
        // Two names of one value, in two paths.
        { .source =
              "let f (p: str) (c: bool): option<FileHandle> =\n    match make p with\n    | Ok h ->\n    "
              "    let manual k = same h\n        match (h, Some k) with\n        | (a, Some b) -> if c "
              "then Some a else Some b\n        | _ -> Some h\n    | Error _ -> None\nlet g (): bool =\n "
              "   match f \"a\" true with\n    | Some h -> look h\n    | None -> false\n",
          .text = "",
          .arms = "20: gives h\n28: File.close h\n" },
        { .source = "let f (p: str) (c: bool): option<FileHandle> =\n    match make p with\n    | Ok h "
                    "->\n        if c then File.close h\n        [h; h].head\n    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // A name for one of two values.
        { .source = "let f (c: bool): option<FileHandle> =\n    match (make \"a\", make \"b\") with\n"
                    "    | (Ok a, Ok b) ->\n        let manual k = if c then a else b\n        Some k\n"
                    "    | _ -> None\n",
          .text = "20:11 nobody is known to close 'a' -> close it when nobody uses it any more\n"
                  "20:17 nobody is known to close 'b' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (): option<FileHandle> =\n    match (make \"a\", make \"b\") with\n"
                    "    | (Ok a, Ok b) ->\n        match [a; b] with\n        | x :: _ -> Some x\n"
                    "        | [] -> None\n    | _ -> None\n",
          .text = "20:11 nobody is known to close 'a' -> close it when nobody uses it any more\n"
                  "20:17 nobody is known to close 'b' -> close it when nobody uses it any more\n",
          .arms = "" },
        // What comes through an `Error`.
        { .source = "let f (h: FileHandle) (c: bool): bool =\n"
                    "    try (if c then Error h else Ok true)? with\n    | Error k -> look k\n",
          .text = "20:13 nobody is known to close 'k' -> if it is yours, close it\n",
          .arms = "" },
        // A later arm that gets a new value.
        { .source = "let f (p: str): bool =\n    match make p with\n    | Error _ -> false\n"
                    "    | _ -> true\n",
          .text = "21:7 nothing closes this value -> take it apart: an arm closes what it names\n",
          .arms = "" },
        { .source = "let f (p: str) (c: bool): bool =\n    match make p with\n"
                    "    | Ok h when c -> look h\n    | _ -> true\n",
          .text = "21:7 nothing closes this value -> take it apart: an arm closes what it names\n",
          .arms = "20: File.close h\n" },
        // Functions that drop or double it.
        { .source = "let f (p: str): list<FileHandle> =\n    match make p with\n"
                    "    | Ok h -> [h] |> filter look\n    | Error _ -> []\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): list<FileHandle> =\n    match make p with\n"
                    "    | Ok h -> replicate 2 h\n    | Error _ -> []\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (): option<FileHandle> =\n    match (make \"a\", make \"b\") with\n"
                    "    | (Ok a, Ok b) -> Some (first a b)\n    | _ -> None\n",
          .text = "",
          .arms = "20: File.close b gives a\n" },
        { .source = "let f (p: str): option<(FileHandle, FileHandle)> =\n    match make p with\n"
                    "    | Ok h -> Some (pair h h)\n    | Error _ -> None\n",
          .text = "20:28 'h' is given out twice -> only one owner can close it: give it out once\n",
          .arms = "20: gives h\n" },
        { .source = "let f (p: str): list<FileHandle> =\n    match make p with\n"
                    "    | Ok h -> [h] |> reverse\n    | Error _ -> []\n",
          .text = "",
          .arms = "20: gives h\n" },
        { .source =
              "let both (): option<(FileHandle, FileHandle)> =\n    match (make \"a\", make \"b\") with\n"
              "    | (Ok a, Ok b) -> Some (a, b)\n    | _ -> None\n"
              "let f (): option<FileHandle> =\n    match both () with\n"
              "    | Some t -> Some t.fst\n    | None -> None\n",
          .text = "24:12 't' holds a value that nothing closes -> take it apart here: an arm closes what "
                  "it names\n",
          .arms = "20: gives a gives b\n" },
        // Only looked at.
        { .source = "let f (p: str): option<FileHandle> =\n    match make p with\n    | Ok h ->\n"
                    "        println ([h; h] |> map File.readLine)\n        Some h\n"
                    "    | Error _ -> None\n",
          .text = "",
          .arms = "20: gives h\n" },
        { .source = "let f (p: str): option<FileHandle> =\n    match make p with\n    | Ok h ->\n"
                    "        match (h, same h) with\n        | (a, _) -> Some a\n    | Error _ -> None\n",
          .text = "",
          .arms = "20: gives h\n" },
        // Recursion.
        { .source = "let f (): bool =\n    match again 3 with\n    | Some h -> look h\n"
                    "    | None -> false\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (): bool =\n    match never 3 with\n    | Some h -> look h\n"
                    "    | None -> false\n",
          .text = "20:12 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        // A function that nobody has looked at.
        { .source = "let f (get: unit -> FileHandle): bool =\n    match get () with\n    | h -> look h\n",
          .text = "20:7 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        // Code that uses it may still run afterwards.
        { .source = "type Reader = { next: unit -> bool }\nlet reader (h: FileHandle): Reader = { next = "
                    "fun () -> look h }\nlet f (p: str): option<Reader> =\n    match make p with\n    | "
                    "Ok h -> Some (reader h)\n    | Error _ -> None\n",
          .text = "22:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source =
              "let f (p: str): bool =\n    let mut read: unit -> bool = fun () -> true\n    match make p "
              "with\n    | Ok h -> read <- (fun () -> look h)\n    | Error _ -> ()\n    read ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (ps: list<str>): bool =\n    let mut read: unit -> bool = fun () -> true\n    "
                    "for h in openAll ps do read <- (fun () -> look h)\n    read ()\n",
          .text = "20:9 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // Loops.
        { .source = "let f (ps: list<str>): unit =\n    for h in openAll ps do println (look h)\n",
          .text = "",
          .arms = "19 loop: File.close\n" },
        { .source = "let f (hs: list<FileHandle>): unit =\n    for h in hs do println (look h)\n",
          .text = "",
          .arms = "" },
        { .source = "let f (hs: list<FileHandle>): unit =\n"
                    "    for h in filter look hs do println (look h)\n",
          .text = "",
          .arms = "" },
        { .source = "let f (ps: list<str>): list<bool> = [for h in openAll ps -> look h]\n",
          .text = "18:42 nothing closes each of these values -> write a 'for' loop, which closes what it "
                  "takes\n",
          .arms = "" },
        // `let use` closes what it is told to.
        { .source = "let f (): bool =\n    let use h = log\n    look h\n",
          .text = "19:13 'h' belongs to 'log', and is closed here -> write 'let manual' if 'log' is still "
                  "used afterwards\n",
          .arms = "" },
        { .source = "let f (p: str): bool =\n    match make p with\n    | Ok h ->\n"
                    "        let use k = h\n        look k\n    | Error _ -> false\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): result<list<FileHandle>, str> =\n    let use h = (make p)?\n"
                    "    Ok ([1; 2] |> map (fun _ -> h))\n",
          .text = "19:5 'h' is closed at the end of this block, which may give it out -> write 'let "
                  "manual', and close it in the caller\n",
          .arms = "" },
        // Ways out of an arm on which it is not given on.
        { .source = "let f (p: str) (c: bool): unit =\n    for _ in [1; 2] do\n"
                    "        match\n            (match make p with\n            | Ok h ->\n             "
                    "   if c then break\n                Some h\n"
                    "            | Error _ -> None) with\n        | Some k -> println (look k)\n        "
                    "| None -> ()\n",
          .text = "24:22 'h' is closed at the end of this arm -> take apart with 'match' what can leave "
                  "with '?', and write 'File.close h' where it is not given out\n",
          .arms = "26: File.close k\n22: File.close h\n" },
        { .source = "let f (p: str) (c: bool): unit =\n    for _ in [1; 2] do\n"
                    "        match\n            (match make p with\n            | Ok h ->\n             "
                    "   if c then continue\n                Some h\n"
                    "            | Error _ -> None) with\n        | Some k -> println (look k)\n        "
                    "| None -> ()\n",
          .text = "24:22 'h' is closed at the end of this arm -> take apart with 'match' what can leave "
                  "with '?', and write 'File.close h' where it is not given out\n",
          .arms = "26: File.close k\n22: File.close h\n" },
        { .source = "let f (p: str): result<option<FileHandle>, Error> =\n    match make p with\n    | "
                    "Ok h ->\n"
                    "        & echo x\n        Ok (Some h)\n    | Error _ -> Ok None\n",
          .text = "22:18 'h' is closed at the end of this arm -> take apart with 'match' what can leave "
                  "with '?', and write 'File.close h' where it is not given out\n",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): option<FileHandle> =\n    match make p with\n    | Ok h ->\n"
                    "        let use k = h\n        Some h\n    | Error _ -> None\n",
          .text = "22:14 'h' may be closed here already -> close it in each path that does not give it out\n",
          .arms = "20: gives h\n" },
    }));
}

TEST_CASE("Ownership: a function that can be assigned gives a value that is not sure")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "let f (g: FileHandle): bool =\n"
                    "    let mut open1: str -> result<FileHandle, str> = fun p -> make p\n"
                    "    open1 <- (fun p -> Ok g)\n"
                    "    match open1 \"d\" with\n"
                    "    | Ok h -> look h\n"
                    "    | Error _ -> false\n",
          .text = "22:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        { .source = "let f (g: FileHandle): option<FileHandle> =\n"
                    "    let mut get: unit -> option<FileHandle> = fun () -> None\n"
                    "    get <- (fun () -> Some g)\n"
                    "    get ()\n"
                    "let t (g: FileHandle): bool =\n"
                    "    match f g with\n"
                    "    | Some h -> look h\n"
                    "    | None -> false\n",
          .text = "24:12 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a function that something holds can give what it uses")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "type Source = { get: unit -> option<FileHandle> }\n"
                    "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let s = { get = fun () -> Some h }\n"
                    "        s.get ()\n"
                    "    | Error _ -> None\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "type Source = { get: unit -> option<FileHandle> }\n"
                    "let through (h: FileHandle): option<FileHandle> =\n"
                    "    let s = { get = fun () -> Some h }\n"
                    "    s.get ()\n"
                    "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        through h\n"
                    "    | Error _ -> None\n",
          .text = "24:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match [fun () -> Some h] with\n"
                    "        | [get] -> get ()\n"
                    "        | _ -> None\n"
                    "    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match (1, fun () -> Some h) with\n"
                    "        | (_, get) -> get ()\n"
                    "    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let (get, _) = ((fun () -> Some h), 1)\n"
                    "        get ()\n"
                    "    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "type Source = { get: unit -> option<FileHandle> }\n"
                    "let f (p: str): option<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let get () = Some h\n"
                    "        let s = { get = get }\n"
                    "        s.get ()\n"
                    "    | Error _ -> None\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str): list<FileHandle> =\n"
                    "    match make p with\n"
                    "    | Ok h -> [fun () -> h] |> map (fun get -> get ())\n"
                    "    | Error _ -> []\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // What it gives has no file in it.
        { .source = "type Reader = { next: unit -> bool }\n"
                    "let f (p: str): bool =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let r = { next = fun () -> look h }\n"
                    "        r.next ()\n"
                    "    | Error _ -> false\n",
          .text = "",
          .arms = "21: File.close h\n" },
    }));
}

TEST_CASE("Ownership: code beside a value counts as its user")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "let openBoth (p: str): option<(FileHandle, (unit -> bool))> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, (fun () -> look h))\n"
                    "    | Error _ -> None\n"
                    "let f (): option<(unit -> bool)> =\n"
                    "    match openBoth \"a\" with\n"
                    "    | Some (h, read) -> Some read\n"
                    "    | None -> None\n",
          .text = "24:13 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "20: gives h\n" },
        { .source = "let openBoth (p: str): option<(FileHandle, (unit -> bool))> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, (fun () -> look h))\n"
                    "    | Error _ -> None\n"
                    "let f (): option<(unit -> bool)> =\n"
                    "    match openBoth \"a\" with\n"
                    "    | Some (h, _) as r ->\n"
                    "        match r with\n"
                    "        | Some (_, read) -> Some read\n"
                    "        | None -> None\n"
                    "    | None -> None\n",
          .text = "24:13 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "20: gives h\n" },
        { .source = "let openLines (p: str): option<(FileHandle, seq<bool>)> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, seq { yield (look h) })\n"
                    "    | Error _ -> None\n"
                    "let f (): seq<bool> =\n"
                    "    match openLines \"a\" with\n"
                    "    | Some (h, lines) -> lines\n"
                    "    | None -> seq {}\n",
          .text = "24:13 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "20: gives h\n" },
        { .source = "type Reader = { file: FileHandle; next: unit -> bool }\n"
                    "let openReader (p: str): option<Reader> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some { file = h; next = fun () -> look h }\n"
                    "    | Error _ -> None\n"
                    "let f (): bool =\n"
                    "    let mut next: unit -> bool = fun () -> true\n"
                    "    match openReader \"a\" with\n"
                    "    | Some { file = h; next = n } -> next <- n\n"
                    "    | None -> ()\n"
                    "    next ()\n",
          .text = "26:21 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "21: gives h\n" },
        { .source = "type Reader = { file: FileHandle; next: unit -> bool }\n"
                    "let openReader (p: str): option<Reader> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some { file = h; next = fun () -> look h }\n"
                    "    | Error _ -> None\n"
                    "let f (): unit -> bool =\n"
                    "    match openReader \"a\" with\n"
                    "    | Some ({ file = h; next = _ } as r) -> r.next\n"
                    "    | None -> (fun () -> true)\n",
          .text = "25:22 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "21: gives h\n" },
        { .source = "let openWith (p: str) (x: 'a): option<(FileHandle, 'a)> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, x)\n"
                    "    | Error _ -> None\n"
                    "let f (x: 'a): option<'a> =\n"
                    "    match openWith \"a\" x with\n"
                    "    | Some (h, y) -> Some y\n"
                    "    | None -> None\n",
          .text = "24:13 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "20: gives h\n" },
        // In a loop.
        { .source = "let openPairs (p: str): list<(FileHandle, (unit -> bool))> =\n"
                    "    match make p with\n"
                    "    | Ok h -> [(h, (fun () -> look h))]\n"
                    "    | Error _ -> []\n"
                    "let f (): bool =\n"
                    "    let mut last: unit -> bool = fun () -> true\n"
                    "    for (h, read) in openPairs \"a\" do last <- read\n"
                    "    last ()\n",
          .text = "24:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "20: gives h\n" },
        // Used only while the value is there.
        { .source = "let openBoth (p: str): option<(FileHandle, (unit -> bool))> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, (fun () -> look h))\n"
                    "    | Error _ -> None\n"
                    "let f (): bool =\n"
                    "    match openBoth \"a\" with\n"
                    "    | Some (h, read) -> read ()\n"
                    "    | None -> false\n",
          .text = "",
          .arms = "20: gives h\n"
                  "24: File.close h\n" },
        { .source = "let openLines (p: str): option<(FileHandle, seq<bool>)> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, seq { yield (look h) })\n"
                    "    | Error _ -> None\n"
                    "let f (): list<bool> =\n"
                    "    match openLines \"a\" with\n"
                    "    | Some (h, lines) -> Seq.toList lines\n"
                    "    | None -> []\n",
          .text = "",
          .arms = "20: gives h\n"
                  "24: File.close h\n" },
        // Two values that have nothing to do with each other.
        { .source = "type Both = { file: result<FileHandle, str>; next: str -> FileHandle }\n"
                    "let f (p: str) (one: str -> FileHandle): str -> FileHandle =\n    match { file = make "
                    "p; next = one } with\n"
                    "    | { file = Ok h; next = n } -> n\n    | { file = _; next = n } -> n\n",
          .text = "",
          .arms = "21: File.close h\n" },
        { .source = "let f (p: str) (read: unit -> bool): unit -> bool =\n"
                    "    match (make p, read) with\n"
                    "    | (Ok h, next) -> next\n"
                    "    | (Error _, next) -> next\n",
          .text = "",
          .arms = "20: File.close h\n" },
    }));
}

TEST_CASE("Ownership: a function can keep code that uses a value")
{
    checkOwners(std::to_array<OwnerRow>({
        // A function of the file, whose own arms are none.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> save r h\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<lazy<bool>>) (h: FileHandle): unit = r.value <- lazy (look h)\n"
                    "let f (p: str) (r: ref<lazy<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> save r h\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<'a>) (x: 'a): unit = r.value <- x\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> save r (seq { yield (look h) })\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    let save (h: FileHandle) = r.value <- seq { yield (look h) }\n"
                    "    match make p with\n"
                    "    | Ok h -> save h\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let save () = r.value <- seq { yield (look h) }\n"
                    "        save ()\n"
                    "    | Error _ -> ()\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // A loop, a `let use`, and one that is closed by hand.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    for h in openAll [p] do save r h\n",
          .text = "20:9 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (p: str) (r: ref<seq<bool>>): result<unit, str> =\n"
                    "    let use h = (make p)?\n"
                    "    save r h\n"
                    "    Ok ()\n",
          .text = "20:5 'h' is closed at the end of this block, which may give it out -> write 'let manual', "
                  "and close it in the caller\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        save r h\n"
                    "        File.close h\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 'h' is closed in this arm, which may give it out -> close it in the caller\n",
          .arms = "" },
        // Code beside the file.
        { .source = "let openLines (p: str): option<(FileHandle, seq<bool>)> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (h, seq { yield (look h) })\n"
                    "    | Error _ -> None\n"
                    "let save (r: ref<seq<bool>>) (s: seq<bool>): unit = r.value <- s\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match openLines \"a\" with\n"
                    "    | Some (h, lines) -> save r lines\n"
                    "    | None -> ()\n",
          .text = "25:13 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "20: gives h\n" },
        // Functions that call each other, and other names.
        { .source = "type Cell = { last: ref<seq<bool>> }\n"
                    "let rec keep (c: Cell) (h: FileHandle) (n: i64): unit =\n"
                    "    if n > 0 then keep c h (n - 1) else store c (linesOf h)\n"
                    "and linesOf (h: FileHandle): seq<bool> = seq { yield (look h) }\n"
                    "and store (c: Cell) (s: seq<bool>): unit =\n"
                    "    let t = s\n"
                    "    c.last.value <- t\n"
                    "let f (p: str) (c: Cell): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> keep c h 2\n"
                    "    | Error _ -> ()\n",
          .text = "27:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // By way of a function that calls another one.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let apply (f: 'a -> unit) (x: 'a): unit = f x\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> apply (save r) h\n"
                    "    | Error _ -> ()\n",
          .text = "22:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let apply (f: 'a -> unit) (x: 'a): unit = f x\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> [h] |> each (fun k -> apply (save r) k)\n"
                    "    | Error _ -> ()\n",
          .text = "22:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let into (r: ref<'a>) (f: unit -> 'a): unit = r.value <- f ()\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> into r (fun () -> seq { yield (look h) })\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let swapped (x: 'a) (f: 'a -> unit): unit = f x\n"
                    "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let later = swapped h\n"
                    "        later (save r)\n"
                    "    | Error _ -> ()\n",
          .text = "22:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // Nobody knows what a function of the caller does.
        { .source = "let f (p: str) (use1: FileHandle -> unit): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> use1 h\n"
                    "    | Error _ -> ()\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str) (all: list<(FileHandle -> unit)>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> all |> each (fun use1 -> use1 h)\n"
                    "    | Error _ -> ()\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // The runtime keeps the function.
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> Completion.register \"x\" (fun _ _ -> if look h then [] else "
                    "[Completion.entry \"a\"])\n"
                    "    | Error _ -> ()\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a function that keeps nothing leaves a value to its arm")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println (File.readLine h)\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let work (h: FileHandle): unit = println (look h)\n"
                    "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> work h\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "21: File.close h\n" },
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> [1; 2] |> each (fun _ -> println (look h))\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println ([1; 2] |> map (fun _ -> look h))\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println (time (fun () -> look h))\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> seq { yield (look h) } |> Seq.each println\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        { .source = "let visit (f: 'a -> unit) (xs: list<'a>): unit = xs |> each (fun x -> f x)\n"
                    "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> visit (fun k -> println (look k)) [h]\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "21: File.close h\n" },
        { .source = "let rec count (h: FileHandle) (n: i64): i64 = if look h then count h n else n\n"
                    "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println (count h 0)\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "21: File.close h\n" },
        // What was read from it is no code.
        { .source = "let f (p: str) (n: ref<bool>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> n.value <- look h\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n" },
        // Whoever writes `let use` says that the caller does not keep it.
        { .source = "let f (p: str) (use1: FileHandle -> unit): result<unit, str> =\n"
                    "    let use h = (make p)?\n"
                    "    use1 h\n"
                    "    Ok ()\n",
          .text = "",
          .arms = "" },
        { .source = "let f (p: str) (readers: list<(FileHandle -> 'a)>): list<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match readers |> map (fun read -> read h) with\n"
                    "        | all ->\n"
                    "            File.close h\n"
                    "            all\n"
                    "    | Error _ -> []\n",
          .text = "",
          .arms = "" },
        // A field of a parameter is a function of the caller, too.
        { .source = "type Reader<'a> = { read: FileHandle -> 'a }\n"
                    "let f (p: str) (reader: Reader<'a>): option<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match reader.read h with\n"
                    "        | r ->\n"
                    "            File.close h\n"
                    "            Some r\n"
                    "    | Error _ -> None\n",
          .text = "",
          .arms = "" },
        { .source = "type Reader<'a> = { read: FileHandle -> 'a }\n"
                    "let f (p: str) (reader: Reader<'a>): result<'a, str> =\n"
                    "    let use h = (make p)?\n"
                    "    Ok (reader.read h)\n",
          .text = "",
          .arms = "" },
        { .source = "type Reader<'a> = { read: FileHandle -> 'a }\n"
                    "let f (p: str) (x: 'a): result<'a, str> =\n"
                    "    let reader = { read = fun _ -> x }\n"
                    "    let use h = (make p)?\n"
                    "    Ok (reader.read h)\n",
          .text = "20:5 'h' is closed at the end of this block, which may give it out -> write 'let manual', "
                  "and close it in the caller\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a new value that something keeps is not sure to be new")
{
    checkOwners(std::to_array<OwnerRow>({
        // A function gives a file that it has kept, too.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let openIt (r: ref<seq<bool>>) (p: str): result<FileHandle, str> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        save r h\n"
                    "        Ok h\n"
                    "    | Error e -> Error e\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match openIt r \"a\" with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "27:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "21: gives h\n" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let openIt (r: ref<seq<bool>>) (p: str): result<FileHandle, str> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        r.value <- seq { yield (look h) }\n"
                    "        Ok h\n"
                    "    | Error e -> Error e\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match openIt r \"a\" with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "27:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "21: gives h\n" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let openIt (r: ref<seq<bool>>) (p: str): result<FileHandle, str> =\n"
                    "    let manual h = (make p)?\n"
                    "    save r h\n"
                    "    Ok h\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match openIt r \"a\" with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        // The argument of a call, a pipe, and what a function that is passed along gives.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let giving (r: ref<seq<bool>>) (h: result<FileHandle, str>): result<FileHandle, str> =\n"
                    "    match h with\n"
                    "    | Ok k -> save r k\n"
                    "    | Error _ -> ()\n"
                    "    h\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match giving r (make \"a\") with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "26:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let giving (r: ref<seq<bool>>) (h: result<FileHandle, str>): result<FileHandle, str> =\n"
                    "    match h with\n"
                    "    | Ok k -> save r k\n"
                    "    | Error _ -> ()\n"
                    "    h\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match \"a\" |> (make >> giving r) with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "26:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let calling (r: ref<seq<bool>>) (open1: unit -> result<FileHandle, str>): "
                    "result<FileHandle, str> =\n"
                    "    match open1 () with\n"
                    "    | Ok k ->\n"
                    "        save r k\n"
                    "        Ok k\n"
                    "    | Error e -> Error e\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match calling r (fun () -> make \"a\") with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "27:10 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        // A `match` as the subject of another one.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match (match make \"a\" with\n"
                    "           | Ok h ->\n"
                    "               save r h\n"
                    "               Some h\n"
                    "           | Error _ -> None) with\n"
                    "    | Some k -> println (look k)\n"
                    "    | None -> ()\n",
          .text = "25:12 nobody is known to close 'k' -> if it is yours, close it\n",
          .arms = "21: gives h\n" },
        // A comprehension.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    for k in [for p in [\"a\"] -> (match make p with | Ok h -> { save r h; h } | Error "
                    "_ -> unreachable)] do\n"
                    "        println (look k)\n",
          .text = "20:9 nobody is known to close 'k' -> if it is yours, close it\n",
          .arms = "20: gives h\n" },
        // Guards, also those of the arms in front.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match make \"a\" with\n"
                    "    | Ok h when test r h -> println (look h)\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "24:10 nobody is known to close 'h' -> close it when nobody uses it any more\n"
                  "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match make \"a\" with\n"
                    "    | Ok h when test r h -> File.close h\n"
                    "    | _ -> ()\n",
          .text = "24:10 'h' is closed in this arm, which may give it out -> close it in the caller\n"
                  "25:7 nothing closes this value -> take it apart: an arm closes what it names\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match (match make \"a\" with\n"
                    "           | Ok h when test r h -> None\n"
                    "           | Ok h -> Some h\n"
                    "           | Error _ -> None) with\n"
                    "    | Some k -> println (look k)\n"
                    "    | None -> ()\n",
          .text = "24:17 nobody is known to close 'h' -> close it when nobody uses it any more\n"
                  "27:12 nobody is known to close 'k' -> if it is yours, close it\n",
          .arms = "25: gives h\n" },
        // Everything that runs in the body of an arm.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println { file = test r h; other = 1 }\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println $\"{test r h}\"\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> (try println 1 finally save r h)\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> if test r h then println 1\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println [test r h]\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println (look h && test r h)\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> ignore (let _x = test r h in 1)\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> while test r h do println 1\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> (match 1 with | n when test r h -> println n | _ -> ())\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let test (r: ref<seq<bool>>) (h: FileHandle): bool =\n"
                    "    save r h\n"
                    "    true\n"
                    "type Pair = { file: bool; other: i64 }\n"
                    "let f (p: str) (r: ref<seq<bool>>): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> println [for n in [1] when test r h -> n]\n"
                    "    | Error _ -> ()\n",
          .text = "25:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // The setter of a property, directly and by way of a function.
        { .source = "let last: ref<seq<bool>> = ref (seq {})\n"
                    "let lines with get () = last.value and set (s: seq<bool>) = last.value <- s\n"
                    "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> lines <- seq { yield (look h) }\n"
                    "    | Error _ -> ()\n",
          .text = "22:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let last: ref<seq<bool>> = ref (seq {})\n"
                    "let lines with get () = last.value and set (s: seq<bool>) = last.value <- s\n"
                    "let put (h: FileHandle): unit = lines <- seq { yield (look h) }\n"
                    "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h -> put h\n"
                    "    | Error _ -> ()\n",
          .text = "23:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a new value that is only looked at stays new")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "let openRead (p: str): result<FileHandle, str> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        println (look h)\n"
                    "        Ok h\n"
                    "    | Error e -> Error e\n"
                    "let f (): unit =\n"
                    "    match openRead \"a\" with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: gives h\n"
                  "26: File.close h\n" },
        { .source = "let f (p: str): unit =\n"
                    "    match make p with\n"
                    "    | Ok h when File.exists p -> println (look h)\n"
                    "    | Ok h when look h -> println 1\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "",
          .arms = "20: File.close h\n"
                  "21: File.close h\n"
                  "22: File.close h\n" },
        // What one arm keeps, another one does not give.
        { .source = "let save (r: ref<seq<bool>>) (h: FileHandle): unit = r.value <- seq { yield (look h) }\n"
                    "let openIt (r: ref<seq<bool>>) (p: str) (c: bool): result<FileHandle, str> =\n"
                    "    match make p with\n"
                    "    | Ok h when c ->\n"
                    "        save r h\n"
                    "        Error \"kept\"\n"
                    "    | Ok h -> Ok h\n"
                    "    | Error e -> Error e\n"
                    "let f (r: ref<seq<bool>>): unit =\n"
                    "    match openIt r \"a\" true with\n"
                    "    | Ok h -> println (look h)\n"
                    "    | Error _ -> ()\n",
          .text = "21:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "24: gives h\n"
                  "28: File.close h\n" },
    }));
}

TEST_CASE("Ownership: nobody warns of a value that the program closes itself")
{
    checkOwners(std::to_array<OwnerRow>({
        // What a function of the caller makes of it can be anything.
        { .source = "let f (p: str) (use1: FileHandle -> 'a): result<'a, str> =\n"
                    "    let use h = (make p)?\n"
                    "    Ok (use1 h)\n",
          .text = "",
          .arms = "" },
        // The `let use` closes it, so the arm need not.
        { .source = "let f (p: str) (use1: FileHandle -> 'a): option<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        let use k = h\n"
                    "        Some (use1 k)\n"
                    "    | Error _ -> None\n",
          .text = "",
          .arms = "" },
        { .source = "let f (p: str) (use1: FileHandle -> 'a): option<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match use1 h with\n"
                    "        | r ->\n"
                    "            File.close h\n"
                    "            Some r\n"
                    "    | Error _ -> None\n",
          .text = "",
          .arms = "" },
        // It is closed, but given on by something that is known to do so.
        { .source =
              "let f (p: str): option<FileHandle> =\n    match make p with\n    | Ok h ->\n"
              "        File.close h\n        Some 1 |> Option.map (fun _ -> h)\n    | Error _ -> None\n",
          .text = "20:10 'h' is closed in this arm, which may give it out -> close it in the caller\n",
          .arms = "" },
        // Nothing closes it, or not on each path.
        { .source = "let f (p: str) (use1: FileHandle -> 'a): option<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h -> Some (use1 h)\n"
                    "    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        { .source = "let f (p: str) (c: bool) (use1: FileHandle -> 'a): option<'a> =\n"
                    "    match make p with\n"
                    "    | Ok h ->\n"
                    "        match use1 h with\n"
                    "        | r ->\n"
                    "            if c then File.close h\n"
                    "            Some r\n"
                    "    | Error _ -> None\n",
          .text = "20:10 nobody is known to close 'h' -> close it when nobody uses it any more\n",
          .arms = "" },
        // The type says that it is the value.
        { .source = "let f (p: str) (use1: FileHandle -> FileHandle): result<FileHandle, str> =\n"
                    "    let use h = (make p)?\n"
                    "    Ok (use1 h)\n",
          .text = "19:5 'h' is closed at the end of this block, which may give it out -> write 'let manual', "
                  "and close it in the caller\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a list whose values nothing closes")
{
    checkOwners(std::to_array<OwnerRow>({
        { .source = "let f (ps: list<str>): unit =\n"
                    "    match openAll ps with\n"
                    "    | files -> each File.close files\n",
          .text = "",
          .arms = "" },
        { .source = "let openGood (ps: list<str>): list<FileHandle> =\n"
                    "    ps |> map make |> fold [] (fun good r -> match r with | Ok h -> h :: good | Error _ "
                    "-> good)\n"
                    "let f (ps: list<str>): unit =\n"
                    "    for h in openGood ps do println (look h)\n",
          .text = "21:9 nobody is known to close 'h' -> if it is yours, close it\n",
          .arms = "" },
        { .source = "let openGood (ps: list<str>): list<FileHandle> =\n"
                    "    ps |> map make |> fold [] (fun good r -> match r with | Ok h -> h :: good | Error _ "
                    "-> good)\n"
                    "let f (ps: list<str>): unit =\n"
                    "    for h in openGood ps do File.close h\n",
          .text = "",
          .arms = "" },
        { .source = "let f (ps: list<str>): unit =\n"
                    "    for r in map make ps do\n"
                    "        match r with\n"
                    "        | Ok h -> println (look h)\n"
                    "        | Error _ -> ()\n",
          .text = "19:9 'r' holds a value that nothing closes -> make it in the loop, and take it apart with "
                  "'match': an arm closes what it names\n",
          .arms = "" },
    }));
}

TEST_CASE("Ownership: a type that is too large to look through can hold anything")
{
    // More types than a search looks at, each in the next one.
    constexpr auto Depth = 1100;
    auto const typesAround = [Depth](std::string_view innermost) {
        auto types = std::format("type T0 = {{ part: {} }}\n", innermost);
        for (auto const level: std::views::iota(1, Depth))
            types += std::format("type T{} = {{ part: T{} }}\n", level, level - 1);
        return types;
    };
    auto const whole = std::format("T{}", Depth - 1);
    auto const line = Depth + 1; // The first one behind the types.

    struct Row
    {
        std::string_view innermost;
        std::string_view source; ///< `BIG` stands for the largest type.
        std::string text;
        std::string_view arms;
    };

    auto const unknown = [&](int row, int column) {
        return std::format("{}:{} nobody is known to close 'h' -> close it when nobody uses it any more\n",
                           line + row,
                           column);
    };
    for (auto const& [innermost, source, text, arms]: std::to_array<Row>({
             // What a function makes of the file can have it inside.
             { .innermost = "FileHandle",
               .source = "let into (h: FileHandle) (old: BIG): BIG = unreachable\n"
                         "let f (p: str) (old: BIG): option<BIG> =\n    match File.open p \"r\" with\n"
                         "    | Ok h -> Some (into h old)\n    | Error _ -> None\n",
               .text = unknown(3, 10),
               .arms = "" },
             // It can also have code inside that uses the file.
             { .innermost = "unit -> bool",
               .source = "let into (h: FileHandle) (old: BIG): BIG = unreachable\n"
                         "let f (p: str) (old: BIG): option<BIG> =\n    match File.open p \"r\" with\n"
                         "    | Ok h -> Some (into h old)\n    | Error _ -> None\n",
               .text = unknown(3, 10),
               .arms = "" },
             // Nobody knows that the part has the file, so it is no error.
             { .innermost = "i64",
               .source = "let f (p: str) (c: bool) (old: BIG): option<BIG> =\n"
                         "    match File.open p \"r\" with\n    | Ok h ->\n"
                         "        match (old, h) with\n        | both -> if c then Some both.fst else None\n"
                         "    | Error _ -> None\n",
               .text = unknown(2, 10),
               .arms = "" },
             // No rule refuses such a value.
             { .innermost = "i64",
               .source = "let f (old: BIG): BIG =\n    let _ = old\n    let next = old\n"
                         "    let cell = ref next\n    match cell.value with\n    | { part = _ } -> next\n",
               .text = "",
               .arms = "" },
         }))
    {
        auto program = std::string { source };
        for (auto at = program.find("BIG"); at != std::string::npos; at = program.find("BIG"))
            program.replace(at, 3, whole);
        CAPTURE(innermost, source);
        auto const found = ownedIn(typesAround(innermost) + program);
        CHECK(found.text == text);
        CHECK(found.arms == arms);
    }
}

TEST_CASE("Ownership: a file is examined for all that can be found without its tree")
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    auto source = FileModuleSource { files, {} };
    auto checker = Checker { builtInLibrary().catalogue, source };
    auto const both = [&](std::string const& text) {
        auto const examined = messages(checker.examine(text, "/t.endo").diagnostics);
        CHECK(examined == messages(checker.check(text, "/t.endo").front().diagnostics));
        return examined;
    };
    CHECK(
        both("let make (n: str): result<FileHandle, str> = File.open n \"r\"\n"
             "let f () =\n    match make \"a\" with\n    | Ok file ->\n        println 1\n        fun () -> "
             "File.readLine file\n    | Error _ -> fun () -> Ok None\nignore (f ())\n")
            .contains("'file' is closed at the end of this arm"));
    CHECK(both("& echo {1..99999}\n").contains("more than 10,000 words"));
}

TEST_CASE("Ownership: the library has every function that the lowering calls")
{
    CHECK(std::ranges::is_sorted(CalledFunctions));
    for (auto const name: CalledFunctions)
    {
        CAPTURE(name);
        CHECK(builtInLibrary().catalogue.findFunction(name) != nullptr);
    }
}

TEST_CASE("Ownership: the kinds come from the catalogue")
{
    auto const& catalogue = builtInLibrary().catalogue;
    auto const& kinds = catalogue.ownedKinds();
    for (auto const& type: catalogue.types())
    {
        CAPTURE(type.name);
        auto const* const kind = kinds.find(
            endo::typedtree::NamedType { .module = std::string { BuiltinModule }, .name = type.name });
        CHECK((kind == nullptr) == type.closedBy.empty());
        CHECK((kind == nullptr || kind->finishedBy == type.closedBy));
    }
    CHECK(kinds.isFinishing(BuiltinRef { "File.close" }));
    CHECK_FALSE(kinds.isFinishing(BuiltinRef { "File.open" }));
    CHECK(kinds.find(endo::typedtree::NamedType { .module = "mine", .name = "FileHandle" }) == nullptr);
}

TEST_CASE("Ownership: each definition of a session has its own sources")
{
    auto const& catalogue = builtInLibrary().catalogue;
    auto names = resolvedWith("let private hidden (h: FileHandle): FileHandle = h\n"
                              "let f (p: str): result<FileHandle, str> = File.open p \"r\"\n"
                              "let f (h: FileHandle): FileHandle = hidden h\n",
                              {},
                              endo::typedtree::FileKind::Session);
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = infer(std::move(names.file), catalogue, {}, diagnostics);
    auto const ownership = checkRules(file, catalogue, {}, diagnostics);
    CHECK_THAT(messages({ diagnostics.all().begin(), diagnostics.all().end() }), Catch::Matchers::IsEmpty());
    auto const session = interfaceOf(file, "session:1", {}, &ownership);
    CHECK_FALSE(session.values.contains("hidden"));
    auto const& first = session.values.at("f").sources;
    CHECK(first.hasNew);
    CHECK_FALSE(first.isUnsure);
    auto const& second = session.values.at("f:2").sources;
    CHECK_FALSE(second.hasNew);
    CHECK_FALSE(second.isUnsure);
    CHECK(second.parameters == std::vector { Kept::Once });
}
