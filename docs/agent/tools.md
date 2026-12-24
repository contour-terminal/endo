---
title: Tools & Commands
description: Built-in agent tools, permissions, slash commands, and plan mode.
---

# Tools & Commands

The AI agent has a set of built-in tools. Those that only look at something run at once; the agent asks before
it uses the others.

## Built-in Tools

| Tool | Description |
|------|-------------|
| `read_file` | Read file contents with optional line offset and limit. Lines are numbered and long lines are truncated at 2000 characters. |
| `write_file` | Create or overwrite a file. Parent directories are created automatically. |
| `edit_file` | Exact string replacement in a file. Fails if the search string is ambiguous unless `replace_all` is set. |
| `glob` | Find files matching a glob pattern (`*`, `**`, `?`). Results sorted by modification time. |
| `grep` | Search file contents by regular expression. Supports path and glob filters. |
| `shell_execute` | Run a line [through endo](#lines-of-the-agent). Output is truncated at 30 KB. Default timeout: 2 minutes. |
| `endo_execute` | Evaluate Endo source code and capture its output. Same limits as `shell_execute`. |
| `git` | Execute git operations. Only those that read run without a question. |
| `explore` | Spawn a read-only sub-agent to research the codebase. The sub-agent's conversation is discarded after it returns. |
| `submit_plan` | Submit a structured plan during plan mode exploration. |
| `save_memory` | Persist a memory file to `~/.config/endo/agent-memory/`. Memories are loaded into the system prompt on future sessions. |
| `search` | Unified glob + grep search. Combines file pattern matching and content search in a single tool call. |
| `web_search` | Search the web via DuckDuckGo. |
| `web_fetch` | Fetch a web page and return its content as readable text. HTML is converted to markdown, JSON is pretty-printed. Includes a 15-minute cache. |
| `list_directory` | List directory contents with optional hidden file display and long format (sizes, dates, types). |
| `ask_user` | Ask the user a clarifying question. Supports free-text input or 2–6 multiple-choice options. |

## Lines of the Agent

`shell_execute` and `endo_execute` run a line as if you had typed it: in the language of endo, with its builtins,
pipes and functions of the prelude. Each line runs in an endo of its own, in the folder of the shell. So:

- `cd`, `let` and `exit` of one line do not change the next one, nor your shell.
- `init.endo` is not read, so functions and settings from there are not known.
- There is no terminal and no input: a program that asks for something gets the end of the input.
- When the time is over, or when you cancel, the line ends with all programs that it started.

## Permissions

Endo decides how risky each use of a tool is:

| Risk | For example | What endo does |
|------|-------------|----------------|
| Reads | `read_file`, `grep`, `ls -l`, `git status` | Runs it |
| Changes | `write_file`, `touch x`, `make`, `git commit` | Asks. "Yes, always for this tool" allows all changes with that tool until you leave agent mode |
| Destroys | `rm -rf /`, `git push --force` | Asks each time |
| Unknown | `rm x`, `python x.py`, `ls > x`, `echo $(…)`, `sudo …` | Asks each time |
| Blocked | `vim`, `top`, `git rebase -i` | Refuses: they need a terminal |

A command counts as one that reads only if endo knows it and all of its options, and only while its name means
the usual command where the line runs: one that is built into endo, or a program in `PATH`. It is unknown if

- something of that name is defined there, as in `let ls = & rm x; ls`,
- the program is in the folder of the project, where the agent can write, or in a relative folder of `PATH`, or
- `PATH` is not the one that the shell started with, for example because `init.endo` or a directory config has
  changed it. This holds also for commands such as `ls` and `cat`: they are built into endo, but for some
  options the program in `PATH` takes over. To have fewer questions, set `PATH` before endo starts.

Everything else that endo does not understand is unknown, too, so it asks. This is no sandbox: what you allow
can do whatever you can do. Read the line, which the question shows in full.

!!! warning "What the agent reads, the provider gets"

    Reading needs no question, whatever the file: `read_file` and `cat` also read a private key, and `printenv`
    shows the tokens in your environment. All of it goes to the provider of the model. `web_fetch` and
    `web_search` run without a question, too, so what the agent has read can also get to a web server. Start
    endo without such variables, or as a user who cannot read such files, if that matters.

Without a user, in [`endo agent run`](index.md#from-a-script), a question counts as No.

## Slash Commands

Slash commands are typed directly in the agent prompt:

| Command | Description |
|---------|-------------|
| `/help` | List available commands |
| `/tools` | List all active agent tools |
| `/plan [query]` | Enter plan mode (also activated with **Shift+Tab**) |
| `/new`, `/clear` | Save the conversation and start a new one |
| `/reset` | Forget the conversation |
| `/save [name]`, `/load [name]`, `/delete <name>` | Save a conversation, go on with one, delete one |
| `/rename <new-name>` | Rename the current conversation |
| `/list` | List the saved conversations |
| `/status` | Show the model, and what the conversation has used |
| `/model [name]` | Choose another model, or list them |

## Plan Mode

Plan mode lets the agent explore your codebase before making changes, producing a
step-by-step plan for your review.

### Entering Plan Mode

- Type `/plan` followed by an optional query, or
- Press **Shift+Tab** to cycle into plan mode.

### How It Works

1. **Exploration** -- the agent uses read-only tools (`read_file`, `glob`, `grep`, `git`)
   to understand the codebase. It has a budget of exploration turns (default: 15,
   configurable via [`plan_mode.max_exploration_turns`](configuration.md#plan-mode)).

2. **Plan submission** -- the agent calls `submit_plan` with a structured plan containing:
    - A high-level summary
    - Ordered steps with descriptions, rationale, and file lists
    - Dependency graph between steps
    - Risk assessment and alternative approaches

3. **Review** -- the plan is presented for your approval. You can accept, reject, or ask
   for revisions.

4. **Execution** -- once approved, the agent carries out the plan step by step, and
   asks for permission as always.

### Agent Memory

The `save_memory` tool lets the agent persist notes across sessions. Memory files are
stored in `~/.config/endo/agent-memory/` and automatically loaded into the system prompt
when you next enter agent mode.

This is useful for recording project conventions, architectural decisions, or debugging
insights that the agent should remember.

## Further Reading

- [Overview](index.md) -- What the agent is and how to get started
- [Configuration](configuration.md) -- Keys, models and limits
- [Local LLM Inference](local-llm.md) -- Offline inference with llama.cpp, model management
