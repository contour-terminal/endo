---
title: Agent Configuration
description: Configure the Endo AI agent -- keys, models, limits and what it may do without asking.
---

# Agent Configuration

All settings of the agent are in one file, `~/.config/endo/agent.yml`
(`~/Library/Application Support/endo/agent.yml` on macOS). `endo agent login` and `endo agent logout` change
only the keys in it.

!!! warning "Not in `init.endo` any more"

    The old language had properties for these settings (`agent_provider <- "claude"` and so on). Today's shell
    gives a warning for each such line and ignores it.

## Authentication

Manage API keys from the terminal:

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

API keys are stored in `agent.yml`, which only you can read. You can also give them in environment variables
(`ANTHROPIC_API_KEY`, `OPENAI_API_KEY`, `GEMINI_API_KEY`).

!!! note
    For each provider, the resolution order is: stored API key > environment variable.
    If both are present, the stored key takes precedence.

---

## Settings

Every setting can be left out. This shows the defaults, except for the names of the provider and of the
model file:

```yaml
active_provider: claude          # claude, openai, gemini, openai_compat, local. Left out: the first one with a key
prompt_indicator: "❯"
max_tool_result_size: 30720      # bytes; more than that is cut off before the model gets it
log_tool_uses: true

claude:
  model: claude-sonnet-4-6
  max_tokens: 8192
  thinking_mode: normal          # off, normal, extended
  api_key_env: ANTHROPIC_API_KEY
  prompt_caching: true

openai:
  model: gpt-4o
  max_tokens: 4096

gemini:
  model: gemini-2.5-flash
  max_tokens: 8192

openai_compat:                   # Ollama, vLLM, LM Studio, …
  base_url: http://localhost:11434/v1
  model: qwen2.5-coder:7b

local:                           # see "Local LLM Inference"
  model_path: /home/me/models/model.gguf

plan_mode:
  enabled: true
  max_exploration_turns: 15

explore:
  max_turns: 10

trace:                           # writes each use of a tool into a file
  enabled: false
  max_files: 20
```

A model that you choose with `/model` counts until the shell ends; it does not get into the file.

`endo --agent-trace` writes a trace for one shell. Traces go to `.endo/trace-logs/` of the project, or to
`~/.local/state/endo/trace-logs/` outside of one. They hold what the tools were given and gave back, so look
at them before you give them to somebody.

## Not available for now

- MCP servers (`add_mcp_server`), and settings for the web search: it uses DuckDuckGo
- Settings for the permissions: endo always asks as [Permissions](tools.md#permissions) describes
- The offer to analyze a command that failed

## Further Reading

- [Overview](index.md) -- What the agent is and how to get started
- [Local LLM Inference](local-llm.md) -- Offline inference with llama.cpp, model management
- [Tools & Commands](tools.md) -- Built-in tools, permissions, slash commands, plan mode
