// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string_view>

#include <agent/CommandSafetyAnalyzer.hpp>

using namespace endo::agent;

TEST_CASE("CommandSafetyAnalyzer.readonly_commands", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("ls -la").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("cat /etc/hosts").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("find . -name '*.cpp'").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("wc -l file.txt").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("echo hello").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("pwd").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("head -20 file.txt").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("tail -f log.txt").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("diff file1 file2").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.mutating_commands", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("make -j8").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("cmake --build .").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("npm install").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("cp file1 file2").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("mv old new").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("mkdir -p /tmp/test").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("python script.py").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("gcc -o hello hello.c").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("cargo build").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("pip install requests").risk == ToolRisk::Mutating);
}

TEST_CASE("CommandSafetyAnalyzer.destructive_patterns", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("rm -rf /").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("rm -rf /*").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("rm --no-preserve-root /").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("mkfs.ext4 /dev/sda1").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("dd if=/dev/zero of=/dev/sda").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("shutdown -h now").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("reboot").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("chmod -R 777 /").risk == ToolRisk::Destructive);
}

TEST_CASE("CommandSafetyAnalyzer.interactive_commands_blocked", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("vim file.txt").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("vi file.txt").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("nvim file.txt").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("nano file.txt").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("top").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("htop").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("man ls").risk == ToolRisk::Blocked);

    // Interactive is marked in the result.
    auto const result = CommandSafetyAnalyzer::classify("vim file.txt");
    CHECK(result.isInteractive);
}

TEST_CASE("CommandSafetyAnalyzer.interactive_git_commands", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("git rebase -i HEAD~3").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("git add -i").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("git add -p").risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("git rebase --interactive HEAD~3").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.python_non_interactive", "[agent][safety]")
{
    // Python with -c flag or .py file is non-interactive.
    CHECK(CommandSafetyAnalyzer::classify("python -c 'print(1)'").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("python3 script.py").risk == ToolRisk::Unknown);
    // Plain python without args is interactive.
    CHECK(CommandSafetyAnalyzer::classify("python").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.piped_commands_worst_risk", "[agent][safety]")
{
    // ls | grep is read-only (both segments are read-only).
    CHECK(CommandSafetyAnalyzer::classify("ls | grep foo").risk == ToolRisk::ReadOnly);

    // cat | rm -rf / — the rm segment is destructive.
    CHECK(CommandSafetyAnalyzer::classify("cat file.txt | rm -rf /").risk == ToolRisk::Destructive);

    // ls && make — make is mutating.
    CHECK(CommandSafetyAnalyzer::classify("ls && make").risk == ToolRisk::Mutating);
}

TEST_CASE("CommandSafetyAnalyzer.command_chaining", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("ls && echo hello").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("ls; make").risk == ToolRisk::Mutating);
    CHECK(CommandSafetyAnalyzer::classify("ls || vim file").risk == ToolRisk::Blocked);
}

TEST_CASE("CommandSafetyAnalyzer.extra_blocked_patterns", "[agent][safety]")
{
    auto const blocked = std::vector<std::string> { "curl", "wget" };
    CHECK(CommandSafetyAnalyzer::classify("curl http://example.com", blocked).risk == ToolRisk::Blocked);
    CHECK(CommandSafetyAnalyzer::classify("wget http://example.com", blocked).risk == ToolRisk::Blocked);
    // Without extra patterns, curl/wget are unknown.
    CHECK(CommandSafetyAnalyzer::classify("curl http://example.com").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.empty_and_whitespace", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("   ").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.path_prefix_stripped", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("/usr/bin/ls -la").risk == ToolRisk::ReadOnly);
    CHECK(CommandSafetyAnalyzer::classify("/bin/cat /etc/hosts").risk == ToolRisk::ReadOnly);
}

TEST_CASE("CommandSafetyAnalyzer.sudo_prefix", "[agent][safety]")
{
    // With other rights even a read-only command has to be asked about.
    CHECK(CommandSafetyAnalyzer::classify("sudo ls").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("sudo cat /etc/shadow").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("sudo rm -rf /").risk == ToolRisk::Destructive);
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
    CHECK(CommandSafetyAnalyzer::classify("git push --force").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("git push -f").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("git reset --hard").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("git clean -f").risk == ToolRisk::Destructive);
}

TEST_CASE("CommandSafetyAnalyzer.unknown_commands_are_unknown", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("some_unknown_tool arg1 arg2").risk == ToolRisk::Unknown);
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
        CHECK(CommandSafetyAnalyzer::classify(command).risk == ToolRisk::Unknown);
    }
    for (auto const* const command: {
             "find src -type f -name '*.cpp' -maxdepth 2",
             "find -L . -print0",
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
        CHECK(CommandSafetyAnalyzer::classify(command).risk == ToolRisk::ReadOnly);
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
        CHECK(CommandSafetyAnalyzer::classify(command).risk == ToolRisk::Unknown);
    }
    // Such a line can still be worse.
    CHECK(CommandSafetyAnalyzer::classify("echo $(rm -rf /)").risk == ToolRisk::Destructive);
    CHECK(CommandSafetyAnalyzer::classify("echo $HOME; vim x").risk == ToolRisk::Blocked);
    // Known commands that change something are no better than others.
    CHECK(CommandSafetyAnalyzer::classify("make > log").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("make $(x)").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.only_programs_of_the_system_are_known", "[agent][safety]")
{
    for (auto const* const command:
         { "./ls", "bin/ls", "/tmp/ls", "/usr/bin/../../tmp/ls", "~/ls", "../make" })
    {
        CAPTURE(command);
        CHECK(CommandSafetyAnalyzer::classify(command).risk == ToolRisk::Unknown);
    }
    CHECK(CommandSafetyAnalyzer::classify("PATH=. ls").risk == ToolRisk::Unknown);
}

TEST_CASE("CommandSafetyAnalyzer.unknown_in_a_chain", "[agent][safety]")
{
    CHECK(CommandSafetyAnalyzer::classify("ls && rm x").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("ls&rm x").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("make; rm x").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("rm x || ls").risk == ToolRisk::Unknown);
    CHECK(CommandSafetyAnalyzer::classify("cat x | sh").risk == ToolRisk::Unknown);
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
        CHECK(CommandSafetyAnalyzer::classify(command).risk == ToolRisk::Unknown);
    }
}
