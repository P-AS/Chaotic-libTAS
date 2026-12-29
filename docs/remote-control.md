# Local control socket (Linux)

The optional control API runs in the libTAS frontend's game-loop thread. It
does not change the existing socket connecting the frontend to the game.
No extra dependency is required: the server uses POSIX Unix sockets and
QtCore JSON support.

## Enable the server

Use a private directory (owned by your user, with no group or other permissions)
and set the socket path **before starting libTAS**:

```sh
dir="$(mktemp -d)"
export LIBTAS_CONTROL_SOCKET="$dir/control.sock"
Chaotic-libTAS
```

The server is disabled if the variable is unset. The socket appears after the
game handshake; commands are processed once the game has a window and reaches
a frame boundary, including while paused. Use a unique absolute path for each
instance. Existing paths are never removed on startup. The socket is removed
on normal game-loop exit; after a crash, choose a fresh path or remove the stale
socket after checking no libTAS instance is listening.

## Protocol

Connect one client to the Unix stream socket. Send one UTF-8 JSON object
terminated by a newline per request. Read one newline-terminated JSON object in
reply. A request can include an optional string, number, or null `id`, echoed in
its response. Keep the connection open while waiting for the reply (do not
half-close it). Requests are handled in order, and a pending `step` finishes
before any subsequent request is executed. Limit buffered requests to 1 MiB.

Successful status responses contain `ok: true`, `frame`, `movie_frames`,
`running` and `recording` (0 = none, 1 = write, 2 = read). Frame counters are
decimal strings to avoid loss of precision in Qt 5 JSON numbers. Errors have
`ok: false` and a human-readable `error`. Save/load responses additionally
contain `slot`. Operations use the next available frame boundary; neither a
socket write nor an input-setting acknowledgment implies a frame has executed.

| Command | Fields | Meaning |
| --- | --- | --- |
| status | none | Current boundary and recording status |
| pause / resume | none | Idempotent stop/run |
| save_state / load_state / load_branch | slot (1-10) | Pause, then synchronously invoke the existing state operation |
| hotkey | name, pressed (optional) | Invoke a named existing hotkey |
| step | frames (default 1, max 100000), inputs (optional) | Pause and advance exactly N boundaries; respond after the new boundary |
| set_inputs | inputs | Replace device inputs for the next executed frame |
| hold_inputs | inputs | Replace device inputs on every frame until released |
| clear_inputs | none | Neutral device inputs for the next executed frame |
| release_inputs | none | Restore normal input handling |
| get_inputs | frame (zero-based integer) | Retrieve stored device inputs for an existing movie frame |
| replace_frames | start (zero-based integer), inputs (array) | Replace device inputs in 1-4096 existing, unexecuted movie frames |

Use hotkey names `play_pause`, `fastforward`, `toggle_fastforward`,
`read_write`, `screenshot`, and `toggle_encode`. Only `fastforward` accepts
`pressed: false`; use `step` for frame advance so autorepeat is not activated.
The screenshot and encode commands acknowledge dispatch rather than completion
of external file output.

The `inputs` object accepts these optional fields (omitted devices are neutral):

- `keys`: up to 16 unique X11 keysyms, as names (e.g. `"Left"`, `"space"`)
  or positive integer keysym values.
- `mouse`: optional `x`, `y`, `wheel` signed integers, `mode` ("absolute"
  or "relative"), and `buttons` bitmask (0-31). Coordinates are in game-window
  space, not desktop coordinates. Mouse support must be enabled.
- `controllers`: array indexed from controller zero, up to the configured
  controller count. Entries can be null (neutral), or objects with optional
  `buttons` (0-65535 bitmask) and `axes` (six signed 16-bit integers).

For example:

```json
{"cmd":"step","frames":3,"inputs":{"keys":["Left","space"]}}
```

An explicit `step.inputs` overrides inputs for all N frames in that step,
without replacing an existing pending or held override. Device overrides
replace keyboard, controller, mouse and input events, but retain misc movie
metadata such as framerate, realtime and flags. Remote inputs win over Lua
and locked inputs, and are committed before being sent to the game. In movie
write mode, remotely overridden frames preserve the subsequent movie.
In playback, an override may edit an existing frame or append at the exact
end; it cannot start after a gap.

Successful load operations clear pending/held overrides. A disconnect clears
overrides and cancels any remaining step frames when detected at the next
boundary. All networking is non-blocking; existing synchronous game IPC (e.g.
savestate load) can still take time or fail.

For `replace_frames`, pause in movie playback mode and provide a range at or
after the current boundary, contained in the movie. To change earlier frames,
first load a compatible savestate. The movie edit uses the input editor's
action/changelog mechanism. The API does not automatically rewind.

Remote save/load invokes the normal savestate checks. Operations needing a
GUI confirmation (such as loading a state from an earlier game process) return
an error instead. For reproducible automation, use a supported game with
frame-boundary savestates, keep the game window open, and don't mix manual
UI/game controls or independent Lua runtime control with a pending step.
A game closing/restarting before a step is complete may close the connection
without a reply.

## Python example

```python
import json
import os
import socket

with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
    sock.connect(os.environ["LIBTAS_CONTROL_SOCKET"])
    with sock.makefile("rwb") as stream:
        def rpc(cmd, **kwargs):
            msg = {"cmd": cmd, **kwargs}
            stream.write((json.dumps(msg) + "\n").encode())
            stream.flush()
            line = stream.readline()
            if not line:
                raise EOFError("libTAS disconnected")
            reply = json.loads(line)
            if not reply["ok"]:
                raise RuntimeError(reply["error"])
            return reply

        rpc("pause")
        rpc("load_state", slot=1)
        result = rpc("step", frames=2, inputs={"keys": ["Right"]})
        print("Current frame:", result["frame"])
```

To smoke-test a running patched build, use a disposable game/movie (the test
advances frames and modifies the movie):

```sh
python3 test/remote_control.py "$LIBTAS_CONTROL_SOCKET"
# Optional: also overwrite and reload savestate slot 10
python3 test/remote_control.py "$LIBTAS_CONTROL_SOCKET" --savestates
```
