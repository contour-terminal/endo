---
title: AI Agent Overview
description: Built-in AI agent — setup, providers, and quick start.
---

# AI Agent Overview

!!! warning "Experimental -- opt-in at build time"

    The agent features are experimental and are **not compiled in by default**, and
    the official packages do not have them. They need a build from source with
    `-DENDO_ENABLE_AGENT=ON` at configure time (see
    [Build Options](../getting-started.md#build-options)). Without it, `endo agent`
    reports that agent features are unavailable, and `#` is a character like any other.

Endo includes a built-in AI agent that can read and edit files, run commands, search your
codebase, and fetch pages from the web. It asks before it changes something, reads files outside of the project
or opens a web page.

## Quick Start

1. **Log in** to a provider:

    ```bash
    endo agent login
    ```

    This walks you through selecting a provider and entering an API key. The key is stored
    in `~/.config/endo/agent.yml`.

2. **Choose the provider** in the same file, if you have more than one:

    ```yaml
    active_provider: claude
    ```

3. **Enter agent mode**: press `#` on an empty line of the prompt.

4. **Ask a question** -- the agent can read files, and run commands and make edits if you allow it.

5. **Go back to the shell** with `Escape`.

## Supported Providers

| Provider | Default Model | Context Window |
|----------|---------------|----------------|
| **Claude** (Anthropic) | `claude-sonnet-4-6` | 200,000 tokens |
| **OpenAI** | `gpt-4o` | 128,000 tokens |
| **Google Gemini** | `gemini-2.5-flash` | 1,000,000 tokens |
| **OpenAI-compatible** | `gpt-4o` | 128,000 tokens |
| **Local** (llama.cpp) | Any GGUF model | Configurable (default: 32,768) |

The OpenAI-compatible provider works with local inference servers such as Ollama, vLLM,
and LM Studio.

The **local** provider runs inference entirely on your machine via
[llama.cpp](https://github.com/ggml-org/llama.cpp) -- no API key or internet connection
required. See [Local LLM Inference](local-llm.md) for setup instructions.

## CLI Commands

Manage provider authentication from the terminal without entering agent mode:

```bash
# Interactive login (select provider, enter API key)
endo agent login
endo agent login claude

# Show configured providers and authentication status
endo agent status

# Remove a stored API key
endo agent logout
endo agent logout gemini
```

### Local Model Management

Download, list, and manage GGUF models for local inference:

```bash
# List available and downloaded models
endo agent models list

# Download a curated model
endo agent models download qwen2.5-coder-7b

# Show detailed model information
endo agent models info qwen2.5-coder-7b

# Remove a downloaded model
endo agent models remove qwen2.5-coder-7b
```

See [Local LLM Inference](local-llm.md) for the full guide.

## At the Prompt

| Key | What it does |
|-----|--------------|
| `#` on an empty line | Starts agent mode. Anywhere else it is a character. |
| `Enter` | Sends the message. `/` begins a [command](tools.md#slash-commands), `@` the name of a file to give along. |
| `Escape` | Back to the shell. While the agent works: cancels. On a question: No. |
| `Ctrl+C` | Cancels while the agent works or asks; clears the text otherwise. |
| `Shift+Tab` | [Plan mode](tools.md#plan-mode) |

What you allowed counts until you go back to the shell. The conversation goes on the next time, also in another
shell: it is kept in the folder `.endo` of the project.

## From a Script

`endo agent run` gives the agent one task and ends when that is done:

```bash
endo agent run "What does this project do?"
endo agent run --file task.md --json
endo agent run --max-turns 10 --provider claude --model claude-haiku-4-5 "Summarize the last commits"
endo agent run --auto-approve "Format all files and run the tests"
```

Nobody is there to answer a question, so whatever needs one is **refused**: without `--auto-approve`, the agent
can only read, and only in the current folder. With it, the agent may do everything that you may do, and that includes
`rm -rf`; only programs that need a terminal are still refused (see [Permissions](tools.md#permissions)). Use it where nothing can be lost, such as in a
container.

The exit code is 0 if the agent came to an end, 1 if not, and 130 after `Ctrl+C`.

## Further Reading

- [Configuration](configuration.md) -- Keys, models and limits
- [Local LLM Inference](local-llm.md) -- Offline inference with llama.cpp, model management
- [Tools & Commands](tools.md) -- Built-in tools, permissions, slash commands, plan mode
