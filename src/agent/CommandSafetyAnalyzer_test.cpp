// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <agent/CommandSafetyAnalyzer.hpp>

using namespace endo::agent;

namespace
{

/// Classifies a command where every name means the usual command, in a project without files.
CommandAnalysis classify(std::string_view command, std::span<std::string const> blocked = {})
{
    return CommandSafetyAnalyzer::classify(
        command,
        { .meaningOf = [](std::string_view) { return NameMeaning::Command; },
          .project = ProjectFolder { "/nowhere/home/project", "/nowhere/home" } },
        blocked);
}

} // namespace

TEST_CASE("CommandSafetyAnalyzer.readonly_commands", "[agent][safety]")
{
    CHECK(classify("ls -la").risk == ToolRisk::ReadOnly);
    CHECK(classify("cat hosts").risk == ToolRisk::ReadOnly);
    CHECK(classify("find . -name '*.cpp'").risk == ToolRisk::ReadOnly);
    CHECK(classify("wc -l file.txt").risk == ToolRisk::ReadOnly);
    CHECK(classify("echo hello").risk == ToolRisk::ReadOnly);
    CHECK(classify("pwd").risk == ToolRisk::ReadOnly);
    CHECK(classify("head -20 file.txt").risk == ToolRisk::ReadOnly);
    CHECK(classify("tail -f log.txt").risk == ToolRisk::ReadOnly);
    CHECK(classify("diff file1 file2").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.mutating_commands", "[agent][safety]")
{
    CHECK(classify("make -j8").risk == ToolRisk::Mutating);
    CHECK(classify("cmake --build .").risk == ToolRisk::Mutating);
    CHECK(classify("npm install").risk == ToolRisk::Mutating);
    CHECK(classify("cp file1 file2").risk == ToolRisk::Mutating);
    CHECK(classify("mv old new").risk == ToolRisk::Mutating);
    CHECK(classify("mkdir -p tmp/test").risk == ToolRisk::Mutating);
    CHECK(classify("python script.py").risk == ToolRisk::Unknown);
    CHECK(classify("gcc -o hello hello.c").risk == ToolRisk::Mutating);
    CHECK(classify("cargo build").risk == ToolRisk::Mutating);
    CHECK(classify("pip install requests").risk == ToolRisk::Mutating);
}

TEST_CASE("CommandSafetyAnalyzer.destructive_patterns", "[agent][safety]")
{
    CHECK(classify("rm -rf /").risk == ToolRisk::Destructive);
    CHECK(classify("rm -rf /*").risk == ToolRisk::Destructive);
    CHECK(classify("rm --no-preserve-root /").risk == ToolRisk::Destructive);
    CHECK(classify("mkfs.ext4 /dev/sda1").risk == ToolRisk::Destructive);
    CHECK(classify("dd if=/dev/zero of=/dev/sda").risk == ToolRisk::Destructive);
    CHECK(classify("shutdown -h now").risk == ToolRisk::Destructive);
    CHECK(classify("reboot").risk == ToolRisk::Destructive);
    CHECK(classify("chmod -R 777 /").risk == ToolRisk::Destructive);
}

TEST_CASE("CommandSafetyAnalyzer.interactive_commands_blocked", "[agent][safety]")
{
    CHECK(classify("vim file.txt").risk == ToolRisk::Blocked);
    CHECK(classify("vi file.txt").risk == ToolRisk::Blocked);
    CHECK(classify("nvim file.txt").risk == ToolRisk::Blocked);
    CHECK(classify("nano file.txt").risk == ToolRisk::Blocked);
    CHECK(classify("top").risk == ToolRisk::Blocked);
    CHECK(classify("htop").risk == ToolRisk::Blocked);
    CHECK(classify("man ls").risk == ToolRisk::Blocked);

    // Interactive is marked in the result.
    auto const result = classify("vim file.txt");
    CHECK(result.isInteractive);
}

TEST_CASE("CommandSafetyAnalyzer.interactive_git_commands", "[agent][safety]")
{
    CHECK(classify("git rebase -i HEAD~3").risk == ToolRisk::Blocked);
    CHECK(classify("git add -i").risk == ToolRisk::Blocked);
    CHECK(classify("git add -p").risk == ToolRisk::Blocked);
    CHECK(classify("git rebase --interactive HEAD~3").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.python_non_interactive", "[agent][safety]")
{
    // Python with -c flag or .py file is non-interactive.
    CHECK(classify("python -c 'print(1)'").risk == ToolRisk::Unknown);
    CHECK(classify("python3 script.py").risk == ToolRisk::Unknown);
    // Plain python without args is interactive.
    CHECK(classify("python").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.piped_commands_worst_risk", "[agent][safety]")
{
    // ls | grep is read-only (both segments are read-only).
    CHECK(classify("ls | grep foo").risk == ToolRisk::ReadOnly);

    // cat | rm -rf / — the rm segment is destructive.
    CHECK(classify("cat file.txt | rm -rf /").risk == ToolRisk::Destructive);

    // ls && make — make is mutating.
    CHECK(classify("ls && make").risk == ToolRisk::Mutating);
}

TEST_CASE("CommandSafetyAnalyzer.command_chaining", "[agent][safety]")
{
    CHECK(classify("ls && echo hello").risk == ToolRisk::ReadOnly);
    CHECK(classify("ls; make").risk == ToolRisk::Mutating);
    CHECK(classify("ls || vim file").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.extra_blocked_patterns", "[agent][safety]")
{
    auto const blocked = std::vector<std::string> { "curl", "wget" };
    CHECK(classify("curl http://example.com", blocked).risk == ToolRisk::Blocked);
    CHECK(classify("wget http://example.com", blocked).risk == ToolRisk::Blocked);
    // Without extra patterns, curl/wget are unknown.
    CHECK(classify("curl http://example.com").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.empty_and_whitespace", "[agent][safety]")
{
    CHECK(classify("").risk == ToolRisk::ReadOnly);
    CHECK(classify("   ").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.path_prefix_stripped", "[agent][safety]")
{
    CHECK(classify("/usr/bin/ls -la").risk == ToolRisk::ReadOnly);
    CHECK(classify("/bin/cat hosts").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.sudo_prefix", "[agent][safety]")
{
    // With other rights even a read-only command has to be asked about.
    CHECK(classify("sudo ls").risk == ToolRisk::Unknown);
    CHECK(classify("sudo cat /etc/shadow").risk == ToolRisk::Unknown);
    CHECK(classify("sudo rm -rf /").risk == ToolRisk::Destructive);
}

TEST_CASE("CommandSafetyAnalyzer.isInteractive_helper", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::isInteractive("vim file.txt"));
    CHECK(CommandSafetyAnalyzer::isInteractive("top"));
    CHECK(CommandSafetyAnalyzer::isInteractive("git rebase -i HEAD~3"));
    CHECK_FALSE(CommandSafetyAnalyzer::isInteractive("ls"));
    CHECK_FALSE(CommandSafetyAnalyzer::isInteractive("make"));
    CHECK_FALSE(CommandSafetyAnalyzer::isInteractive("python3 script.py"));
}

TEST_CASE("CommandSafetyAnalyzer.git_destructive_via_shell", "[agent][safety]")
{
    CHECK(classify("git push --force").risk == ToolRisk::Destructive);
    CHECK(classify("git push -f").risk == ToolRisk::Destructive);
    CHECK(classify("git reset --hard").risk == ToolRisk::Destructive);
    CHECK(classify("git clean -f").risk == ToolRisk::Destructive);
}

TEST_CASE("CommandSafetyAnalyzer.unknown_commands_are_unknown", "[agent][safety]")
{
    CHECK(classify("some_unknown_tool arg1 arg2").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.read_only_commands_with_other_arguments", "[agent][safety]")
{
    for (auto const* const command: {
             "find . -delete",
             "find . -name x -exec rm y",
             "find . -fprint out",
             "find ...options",
             "sort -o out in",
             "sort -uo out in",
             "sort --output=out in",
             "sort --outp=out in",
             "sort --compress-program=x in",
             "uniq in out",
             "date -s 12:00",
             "date --set=12:00",
             "date 12242200",
             "hostname other",
             "env rm x",
             "env A=b ls",
             "tree -o out",
             "rg --pre x y",
             "fd -x rm",
             "fd --exec rm",
             "file -C -m x",
             "yq -i x y",
             "xargs rm",
             "tee out",
         })
    {
        CAPTURE(command);
        CHECK(classify(command).risk == ToolRisk::Unknown);
    }
    for (auto const* const command: {
             "find src -type f -name '*.cpp' -maxdepth 2",
             "find -P . -print0",
             "sort -k2,2 -rn in",
             "sort --reverse --key=2 in",
             "uniq -c",
             "uniq -c in",
             "date",
             "date +%s",
             "date -u --iso-8601=seconds",
             "hostname",
             "env",
             "tree -L 2 src",
             "rg -n --glob '*.hpp' name src",
             "fd -e cpp name",
             "file --mime-type x",
         })
    {
        CAPTURE(command);
        CHECK(classify(command).risk == ToolRisk::ReadOnly);
    }
}

TEST_CASE("CommandSafetyAnalyzer.lines_that_mean_more_than_their_words", "[agent][safety]")
{
    for (auto const* const command: {
             "echo x > file",
             "echo x >> file",
             "cat < file",
             "echo $(rm x)",
             "echo `rm x`",
             "echo $HOME",
             "echo (deleteFile x)",
             "ls { rm x }",
             "ls \\; rm x",
             "ls # rm",
             "ls\nrm x",
             "ls\rrm x",
             "ls\trm",
             "ls \x1b[2K",
             "ls \u202e",
             "echo it's; rm x; echo it's",
             "echo \"a; rm x\"",
             "echo 'a | rm x'",
             "echo 'open",
             "echo \"open",
             "\"ls\"",
             "l's'",
             "cat x |> writeFile y",
         })
    {
        CAPTURE(command);
        CHECK(classify(command).risk == ToolRisk::Unknown);
    }
    // Such a line can still be worse.
    CHECK(classify("echo $(rm -rf /)").risk == ToolRisk::Destructive);
    CHECK(classify("echo $HOME; vim x").risk == ToolRisk::Blocked);
    // Known commands that change something are no better than others.
    CHECK(classify("make > log").risk == ToolRisk::Unknown);
    CHECK(classify("make $(x)").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.only_programs_of_the_system_are_known", "[agent][safety]")
{
    for (auto const* const command:
         { "./ls", "bin/ls", "/tmp/ls", "/usr/bin/../../tmp/ls", "~/ls", "../make" })
    {
        CAPTURE(command);
        CHECK(classify(command).risk == ToolRisk::Unknown);
    }
    CHECK(classify("PATH=. ls").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.unknown_in_a_chain", "[agent][safety]")
{
    CHECK(classify("ls && rm x").risk == ToolRisk::Unknown);
    CHECK(classify("ls&rm x").risk == ToolRisk::Unknown);
    CHECK(classify("make; rm x").risk == ToolRisk::Unknown);
    CHECK(classify("rm x || ls").risk == ToolRisk::Unknown);
    CHECK(classify("cat x | sh").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.commands_that_run_a_given_text", "[agent][safety]")
{
    for (auto const* const command: { "awk x y",
                                      "sed -i x y",
                                      "perl -e x",
                                      "node -e x",
                                      "ruby -e x",
                                      "php -r x",
                                      "npx x",
                                      "docker run x",
                                      "podman run x",
                                      "sh -c x",
                                      "endo -c x" })
    {
        CAPTURE(command);
        CHECK(classify(command).risk == ToolRisk::Unknown);
    }
}

TEST_CASE("CommandSafetyAnalyzer.names_with_another_meaning", "[agent][safety]")
{
    auto const withOther = [](std::string_view other) {
        return CommandPlace { .meaningOf =
                                  [other](std::string_view name) {
                                      return name == other ? NameMeaning::Unknown : NameMeaning::Command;
                                  },
                              .project = ProjectFolder { "/nowhere/home/project", "/nowhere/home" } };
    };
    for (auto const* const line:
         { "ls", "cat x | ls", "ls | cat", "pwd; ls", "pwd && ls -l", "pwd || ls", "ls;pwd", " ls " })
    {
        INFO("line: " << line);
        CHECK(classify(line).risk == ToolRisk::ReadOnly);
        CHECK(CommandSafetyAnalyzer::classify(line, withOther("ls")).risk == ToolRisk::Unknown);
        CHECK(CommandSafetyAnalyzer::classify(line, withOther("tree")).risk == ToolRisk::ReadOnly);
        // Who cannot be asked knows nothing.
        CHECK(CommandSafetyAnalyzer::classify(line, {}).risk == ToolRisk::Unknown);
    }
    // Nor can it be allowed for the session.
    CHECK(CommandSafetyAnalyzer::classify("touch x", withOther("touch")).risk == ToolRisk::Unknown);
    // It does not get less risky.
    CHECK(CommandSafetyAnalyzer::classify("rm -rf /x", withOther("rm")).risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("vim x", withOther("vim")).risk == ToolRisk::Blocked);
    // A path is the program, whatever is defined.
    CHECK(CommandSafetyAnalyzer::classify("/usr/bin/ls", withOther("ls")).risk == ToolRisk::ReadOnly);
}
