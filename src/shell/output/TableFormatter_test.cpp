// SPDX-License-Identifier: Apache-2.0
#include <shell/output/TableFormatter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

using namespace endo;

namespace
{

/// @brief One file's worth of fixture data.
struct FileFixture
{
    std::string_view name;
    std::string_view size;
    std::string_view mode = "rw-r--r--";
    int64_t modeBits = 0644;
    bool isDir = false;
    bool isSymlink = false;
    std::string_view target;
    std::string_view path;
};

/// @brief A listing of files, as whoever has the records delivers it.
[[nodiscard]] Table makeListing(std::span<FileFixture const> fixtures)
{
    auto table = Table { .columns = { { .name = "name" },
                                      { .name = "size", .kind = ColumnKind::Size },
                                      { .name = "mode", .kind = ColumnKind::Mode },
                                      { .name = "mtime", .kind = ColumnKind::Time } },
                         .rows = {} };
    for (auto const& f: fixtures)
        table.rows.push_back({ .cells = { std::string { f.name },
                                          std::string { f.size },
                                          std::string { f.mode },
                                          "2023-11-14 22:13:20" },
                               .file = TableFile { .path = std::string { f.path },
                                                   .target = std::string { f.target },
                                                   .isDirectory = f.isDir,
                                                   .isSymlink = f.isSymlink,
                                                   .mode = f.modeBits } });
    return table;
}

/// @brief Strips every SGR and OSC escape sequence, leaving only visible text.
///
/// Used to prove that adding escapes leaves column layout byte-identical.
[[nodiscard]] std::string stripEscapes(std::string_view text)
{
    auto out = std::string {};
    for (auto i = std::size_t { 0 }; i < text.size();)
    {
        if (text[i] != '\033')
        {
            out += text[i++];
            continue;
        }
        // CSI ... final-byte  (SGR and friends)
        if (i + 1 < text.size() && text[i + 1] == '[')
        {
            i += 2;
            while (i < text.size() && (text[i] < '@' || text[i] > '~'))
                ++i;
            if (i < text.size())
                ++i;
            continue;
        }
        // OSC ... ST  (hyperlinks)
        if (i + 1 < text.size() && text[i + 1] == ']')
        {
            i += 2;
            while (i < text.size() && !(text[i] == '\033' && i + 1 < text.size() && text[i + 1] == '\\'))
                ++i;
            i = std::min(text.size(), i + 2);
            continue;
        }
        ++i; // lone ESC
    }
    return out;
}

constexpr auto Fixtures = std::array {
    FileFixture { .name = "docs",
                  .size = "4 KB",
                  .mode = "rwxr-xr-x",
                  .modeBits = 0755,
                  .isDir = true,
                  .path = "/listing/docs" },
    FileFixture { .name = "hello.txt", .size = "42 B", .path = "/listing/hello.txt" },
};

constexpr auto SymlinkFixture = std::array {
    FileFixture {
        .name = "cfg", .size = "3 B", .isSymlink = true, .target = "/etc/real.conf", .path = "/listing/cfg" },
};

[[nodiscard]] TableConfig linkedConfig()
{
    return TableConfig {
        .style = TableStyle::Bordered,
        .useColor = true,
        .showIcons = true,
        .useHyperlinks = true,
        .uriHost = "box",
    };
}

/// @brief Renders @p fixtures as a table under @p config.
[[nodiscard]] std::string renderTable(std::span<FileFixture const> fixtures,
                                      TableConfig const& config = linkedConfig())
{
    return formatTable(makeListing(fixtures), config);
}

} // namespace

TEST_CASE("TableFormatter.kinds_decide_the_alignment")
{
    auto const table = Table { .columns = { { .name = "text" },
                                            { .name = "number", .kind = ColumnKind::Number },
                                            { .name = "size", .kind = ColumnKind::Size },
                                            { .name = "ok", .kind = ColumnKind::Bool } },
                               .rows = { { .cells = { "…é", "7", "42 B", "true" } },
                                         { .cells = { "abc", "1234567", "1.5 KB", "false" } } } };
    // The unit `B` is aligned with the first letter of `KB`.
    CHECK(formatTable(table, { .style = TableStyle::Plain, .useColor = false })
          == "text   number    size  ok   \n"
             "…é          7   42 B   true \n"
             "abc   1234567  1.5 KB  false\n");
}

TEST_CASE("TableFormatter.hyperlinks.emitted_for_each_file")
{
    auto const table = renderTable(Fixtures);

    CHECK(table.find("\033]8;;file://box/listing/docs\033\\") != std::string::npos);
    CHECK(table.find("\033]8;;file://box/listing/hello.txt\033\\") != std::string::npos);
    CHECK(table.find("\033]8;;\033\\") != std::string::npos); // close sequence
}

TEST_CASE("TableFormatter.hyperlinks.absent_when_disabled")
{
    auto config = linkedConfig();
    config.useHyperlinks = false;
    auto const table = renderTable(Fixtures, config);

    CHECK(table.find("]8;;") == std::string::npos);
    // Colors and icons are unaffected: the switch is independent of styling.
    CHECK(table.find("\033[") != std::string::npos);
}

TEST_CASE("TableFormatter.hyperlinks.absent_in_plain_style")
{
    // Plain is what a pipe or redirect gets; it must stay free of escape sequences even if a
    // caller sets useHyperlinks.
    auto config = linkedConfig();
    config.style = TableStyle::Plain;
    config.useColor = false;
    auto const table = renderTable(Fixtures, config);

    CHECK(table.find('\033') == std::string::npos);
}

TEST_CASE("TableFormatter.hyperlinks.preserve_column_alignment")
{
    // The invariant most likely to be broken by a later edit: escapes must not change layout.
    // Rendering with and without links and stripping all escapes must yield identical text.
    auto config = linkedConfig();
    auto const linked = renderTable(Fixtures, config);
    config.useHyperlinks = false;
    auto const unlinked = renderTable(Fixtures, config);

    CHECK(stripEscapes(linked) == stripEscapes(unlinked));
}

TEST_CASE("TableFormatter.hyperlinks.padding_is_outside_the_link")
{
    // Trailing filler must not be clickable, so the close sequence has to come before the pad.
    auto const table = renderTable(Fixtures);

    auto const open = table.find("\033]8;;file://box/listing/docs\033\\");
    REQUIRE(open != std::string::npos);
    auto const close = table.find("\033]8;;\033\\", open + 1);
    REQUIRE(close != std::string::npos);

    // Everything between open and close is the icon, the name and its SGR framing — never a run
    // of padding spaces.
    auto const linked = stripEscapes(table.substr(open, close - open));
    CHECK(linked.find("  ") == std::string::npos);
}

TEST_CASE("TableFormatter.hyperlinks.missing_path_is_not_linked")
{
    // A file whose path is not known must render normally rather than emitting a bogus link.
    constexpr auto Pathless = std::array {
        FileFixture { .name = "orphan.txt", .size = "7 B" },
    };
    auto const table = renderTable(Pathless);

    CHECK(table.find("]8;;") == std::string::npos);
    CHECK(table.find("orphan.txt") != std::string::npos);
}

TEST_CASE("TableFormatter.hyperlinks.truncated_name_keeps_full_uri")
{
    // The URI comes from the path, not from the rendered cell, so a name clipped to fit the
    // column still points at the right file.
    constexpr auto LongName = std::array {
        FileFixture { .name = "a-very-long-file-name-that-will-certainly-be-truncated.txt",
                      .size = "1 B",
                      .path = "/listing/a-very-long-file-name-that-will-certainly-be-truncated.txt" },
    };
    auto config = linkedConfig();
    config.maxColumnWidth = 20;
    auto const table = renderTable(LongName, config);

    CHECK(table.find("file://box/listing/a-very-long-file-name-that-will-certainly-be-truncated.txt")
          != std::string::npos);
    CHECK(table.find("…") != std::string::npos); // the name itself was ellipsised
}

TEST_CASE("TableFormatter.hyperlinks.symlink_row_links_the_link_itself")
{
    // The whole "name -> target" cell is one region pointing at the link, not its target.
    auto const table = renderTable(SymlinkFixture);

    CHECK(table.find("\033]8;;file://box/listing/cfg\033\\") != std::string::npos);
    CHECK(table.find("file:///etc/real.conf") == std::string::npos);
}
