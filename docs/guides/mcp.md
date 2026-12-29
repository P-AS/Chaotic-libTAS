---
layout: page
title: MCP server
permalink: /guides/mcp/
---

libTAS includes a [Model Context Protocol](https://modelcontextprotocol.io) server, so that an AI agent can use it: play and record frames, edit the inputs of the movie, take screenshots, read and search the game memory, use savestates, run Lua code, and launch or stop games.

* TOC
{:toc}

## Setting it up

1. Open `Tools > MCP Server...` and click on `Start`. The server is always stopped when libTAS starts, unless it is started with `--mcp-server`.
2. Give the command shown in that window to the agent, once. For Claude Code, it is `claude mcp add libtas -- /path/to/Chaotic-libTAS --mcp-bridge`. Other agents need the same program and argument, as a server using the standard input and output.
3. Tick `Allow the agent to make changes` if the agent can do more than look. This choice is remembered. The `--mcp-allow-changes` option allows changes for a single run.

The agent starts `Chaotic-libTAS --mcp-bridge`, which has no window and passes the messages to the libTAS that is open. The agent does not need to be restarted when libTAS is. One agent can be connected at a time.

To use two libTAS at once, set the environment variable `LIBTAS_MCP_NAME` to another name for the second one and for its agent. The command shown in the window includes it.

## What the agent can do

Without the permission to make changes, the agent can only use the tools that look: `status`, `screenshot`, `get_input`, `list_states`, `list_markers`, `list_memory`, `read_memory`, `search_start`, `search_filter`, `search_results` and `lua_console`.

With it, there are also:

* `launch_game`, `stop_game`, `pause`, `resume`
* `advance`, `seek`, `advance_until` to play frames, and get memory values on the way
* `set_input`, `insert_frames`, `delete_frames`, `undo`, `redo`, `set_marker`, `set_movie_mode`, `save_movie`
* `save_state`, `load_state`
* `write_memory`
* `run_lua`, `lua_scripts`

**Allowing changes also lets the agent run programs and access files with your rights**, because it can launch any executable and run Lua code. Only allow it for an agent that you trust with that.

## What protects your work

* A copy of the movie is saved in the movie directory (`mcp_<movie>_<date>.ltm`) before the first change that the agent makes to it, each time the game is launched. If the copy fails, the change is refused.
* The agent has to ask explicitly to replace an existing movie or savestate, or to stop a game with unsaved inputs.
* Edits of the inputs are in the undo history of the input editor, like yours.
* Each call is listed in the window, and the title of the main window tells when the server is started.
* Only programs of your user can connect.

## Good to know

* The game and the movie are shared: the agent and you see and change the same ones.
* Going back needs a savestate made in this run of the game, at an earlier frame.
* The agent plays with fast-forward by default, which skips the drawing of some frames. `advance_until` can stop on such a frame: a screenshot then shows an older picture, and the answer says so.
* A value written in memory is not part of the movie. `status` tells the frame of the first write.
* Screenshots need the `ffmpeg` program.
