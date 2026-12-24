// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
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

} // namespace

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
        std::string_view { "'h' is given out twice -> a value has one owner: give it out once" };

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
             { .body = "Some (wrap h)",
               .expected = "'h' is closed at the end of this arm, and 'wrap' may give it out",
               .arms = "7: File.close h\n" },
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
               .expected = "7:16 nothing closes 'h' if it is a new value",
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
    CHECK(kinds.isFinishing("File.close"));
    CHECK_FALSE(kinds.isFinishing("File.open"));
    CHECK(kinds.find(endo::typedtree::NamedType { .module = "mine", .name = "FileHandle" }) == nullptr);
}
