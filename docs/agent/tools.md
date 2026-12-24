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
| `git` | Execute git operations. Only those that read, and only in the project, run without a question. |
| `explore` | Spawn a read-only sub-agent to research the codebase. The sub-agent's conversation is discarded after it returns. |
| `submit_plan` | Submit a structured plan during plan mode exploration. |
| `save_memory` | Persist a memory file to `~/.config/endo/agent-memory/`. Memories are loaded into the system prompt on future sessions. |
| `search` | Unified glob + grep search. Combines file pattern matching and content search in a single tool call. |
| `web_search` | Search the web via DuckDuckGo. |
| `web_fetch` | Fetch a web page and return its content as readable text. HTML is converted to markdown, JSON is pretty-printed. Asks about each address and follows no redirect. Includes a 15-minute cache. |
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
| Reads | `read_file`, `grep`, `ls -l`, `git status`, all in the project | Runs it |
| Changes | `write_file`, `touch x`, `make`, `git commit`, all in the project | Asks. "Yes, always for this tool" allows all changes with that tool until you leave agent mode |
| Destroys | `rm -rf /`, `git push --force` | Asks each time |
| Unknown | `rm x`, `python x.py`, `ls > x`, `echo $(…)`, `sudo …`, `cat ~/.ssh/config`, `web_fetch` | Asks each time |
| Blocked | `vim`, `top`, `git rebase -i` | Refuses: they need a terminal |

A command counts as one that reads only if endo knows it and all of its options, and only while its name means
the usual command where the line runs: one that is built into endo, or a program in `PATH`. It is unknown if

- something of that name is defined there, as in `let ls = & rm x; ls`,
- the program is in the folder of the project, where the agent can write, or in a relative folder of `PATH`, or
- `PATH` is not the one that the shell started with, for example because `init.endo` or a directory config has
  changed it. This holds also for commands such as `ls` and `cat`: they are built into endo, but for some
  options the program in `PATH` takes over. To have fewer questions, set `PATH` before endo starts.

### Files

The project is the folder in which you start the agent, with everything below it. What counts is where a path
really leads, behind symbolic links and `..`; if that is not what the agent has written, the question shows it.
This holds for the tools for files, for `git`, and for the arguments of the commands in a line. Endo asks each
time about

- reading outside of the project,
- writing outside of the project, and
- writing in the project where a program obeys by itself what it finds: `.git`, `.gitattributes`, `.envrc`,
  `.local-env.endo`, `.vscode`, `.claude` and the like. Otherwise the agent could write a command into
  `.git/config` that the next `git status` runs.

Your home directory is no project: if you start the agent there, or above it, endo asks about every file.

Some harmless lines are asked about as well, since endo does not know which argument is a path: `grep /etc x`
looks for a text, but it could be a file.

### Limits

Everything else that endo does not understand is unknown, too, so it asks. This is no sandbox: what you allow
can do whatever you can do. Read the line, which the question shows in full.

`make`, `npm`, `cargo` and other build tools do what the files of the project say. So once you have allowed
all changes both for `write_file` and for `shell_execute`, the agent can run anything.

!!! warning "What the agent reads, the provider gets"

    All files of the project can be read without a question, also a `.env` with passwords, and `printenv` shows
    the tokens in your environment. All of it goes to the provider of the model. Start endo without such
    variables, if that matters.

    `web_fetch` asks about each address, since an address can carry away what the agent has read. It follows no
    redirect, but tells the agent the new address. `web_search` runs without a question and sends its query to
    DuckDuckGo.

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
