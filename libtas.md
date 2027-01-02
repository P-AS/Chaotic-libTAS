# libTAS

This document records what was learned while testing native Linux games under
libTAS: problems found, how they were fixed, design choices, and what is still
open. It is the equivalent of `wine.md` for games that are not Windows
programs. Keep it up to date when working on anything native-game related
(see `AGENTS.md`). Wine specific problems stay in `wine.md`.

Tested setup: Arch Linux, Mesa llvmpipe (`opengl_soft=true`), rootful Xwayland
display, libTAS built from `next` with `cmake`. Games used for testing:

- **La-Mulana** (Steam app 230700, Nigoro, version 1.5.5.2, 32-bit ELF, its
  own SDL2, OpenAL and `libsteam_api.so` in `lib/`, OpenGL 2). Works with
  `sleep_handling=3` and `virtual_steam=true`, see [La-Mulana](#la-mulana).
- **SRB2 Legacy** (`next` branch, migrated to SDL3 in b9672ea9, built from
  source, 64-bit, the system SDL3 and SDL3_mixer). Works with `-nofork` and the
  time-tracking of `SDL_GetPerformanceCounter()`, see [SDL3 games](#sdl3-games).
- **Moon Child FE** (Linux x64 build, SDL 3.4.10 linked statically, with its
  dynamic API, OpenGL). Works with the defaults, see [SDL3 games](#sdl3-games).
- **SRB2 Classic** (2.2.17 beta12 AppImage, extracted, its own SDL 3.4.0 in
  `usr/lib`, software renderer drawing with `SDL_UpdateWindowSurface()`). Works
  with `SRB2CLASSICWADDIR` set to `usr/share/games/srb2classic`, see
  [SDL3 games](#sdl3-games).
- **Sonic XG** (Time Attack Preview 1.2 AppImage, extracted, GameMaker
  v2026.0 "YoYo Games Linux Runner V1.3", 64-bit, GLX, OpenAL Soft and its
  other libraries in `usr/lib`). Works with the defaults, see
  [GameMaker games](#gamemaker-games).

## Basics that matter for a native game

- A 32-bit game needs `libtas32.so`, which is not built by default
  (`LIBTAS_BUILD_I386`, or `LIBTAS_I386_LIB_ONLY` for only the 32-bit
  library). It needs the multilib toolchain (`gcc -m32`) and the 32-bit
  libraries (`lib32-glibc`, `lib32-gcc-libs`, X11, X11-xcb, asound, here from
  the Arch `lib32-*` packages). Build it in its own directory so that the
  normal build tree is left alone, and give it to the program with
  `--libtas32-so-path`:
  `cmake -S . -B /somewhere/build32 -DLIBTAS_I386_LIB_ONLY=ON -DCMAKE_CXX_FLAGS="-O2 -g" -DCMAKE_C_FLAGS="-O2 -g"`.
  Without `-g` nothing in a crash inside `libtas32.so` can be resolved.
- Audio mixing and encoding need a 32-bit `libswresample` at runtime: without
  it, the log says `Could not link to swr_alloc, disable audio mixing`, and the
  game runs silently. The `lib32-ffmpeg` package of the AUR is not used here (it
  pulls many dependencies, some orphaned, which is a security risk). The libraries
  of Ubuntu's i386 packages, from a distrobox, work on the host without installing
  anything: only four files are not already provided by the Arch `lib32-*`
  packages, and libTAS adds `<datadir>/lib_i386` (`~/.local/share/Chaotic-libTAS/lib_i386`)
  to the library path of a 32-bit game. libswresample is loaded with `dlopen()`,
  from `.so.2` to `.so.6`, so there is no need to rebuild:
  `distrobox enter ubuntu -- sh -c 'cd /usr/lib/i386-linux-gnu && cp -L
  libswresample.so.6 libavutil.so.60 libsoxr.so.0 libOpenCL.so.1
  ~/.local/share/Chaotic-libTAS/lib_i386/'` (with `libswresample6:i386` in the box,
  Ubuntu 26.04). These were tested with `libtas32.so` built with the headers of
  FFmpeg 9 of Arch and the libraries of FFmpeg 8 of Ubuntu.
- libTAS has one "main thread": the thread that last reached a frame boundary
  (a buffer swap, or enough accumulated sleep). The frame count, the
  deterministic time and the audio mixing advance only at its boundaries.
  Which threads advance game time with their sleeps is the `sleep_handling`
  setting (`0` never, `1` only the main thread, `2` every thread, `3` only the
  main thread while the other threads wait for the game time). The
  settings of the debug pane are `debug_state` (bits: `1` uncontrolled time,
  `2` native events, `4` keep main thread as first thread, `8` native file
  I/O, `16` native internet); it can be set with `-s debug_state=N` (added
  for this document, it was only in the UI).
- With `debug_state` bit `1` (uncontrolled time) the game sees the real
  clock: nothing is deterministic, so it is only useful to find out whether a
  game works at all, but the frame counter then counts the frames that the
  game draws (the title shows the real fps).
- `-s` settings are not saved in the ini files, and the settings of a per-game
  ini win over `-s` only for the logging keys that the ini holds.

## La-Mulana

The game works with controlled time: use `sleep_handling=3` ("Main thread
advances time, other threads wait" in the runtime settings) and
`virtual_steam=true`. Inputs, movies and savestates work, and runs are
deterministic (see [Results](#results-with-sleep_handling3)). It needs
`libtas32.so`.

The TASVideos compatibility page says: "Only run with Uncontrolled time and
Native events. At least three different threads render on screen". Findings:

### How the game is built

Found with `eu-stack -p <pid>` (works on a 32-bit process, the binary has
symbols) and `nm`/`objdump -d -M intel` on `LaMulana.bin.x86`:

- **First thread** (`main`): `SteamAPI_Init`, SDL init, `freopen64` of stdout
  and stderr into `log-out.txt` and `log-err.txt` in the preferences folder,
  creates the window and the first GL context, starts the other threads, and
  then only runs `loopIteration()`: `SDL_PollEvent()` in a loop with no sleep
  (5 million calls in about 14 s under libTAS), window and resolution requests. It
  never draws and never sleeps. It makes the GL context current a few times
  at startup.
- **Logic thread** (`lamulanaMain` then `lamulanaMainThreadIteration()`): runs
  the game as a state machine on a global (`0x89688c0` in the 1.5.5.2 binary).
  Startup states: 2 (`LamulnaInitialize`), 3 (loading), then 4 (loading
  finished, the game proper; names are guesses from the function names). It
  takes a mutex and calls `glXMakeCurrent()` twice per cycle, to load and
  draw with the single GL context (74 calls in the stuck controlled run, 1100
  in the 766 frames of the working run), and waits with `OSSleepTicks()`
  (`SDL_Delay()`) between iterations. In state 3 it only calls
  `OSSleepTicks(500)` over and over.
- **System thread** (`lamulanaSystemThread`, `mySleep()`): runs callbacks that
  `lamulanaMain` registers with `setSystemCallBack()`: `checktimer` every
  1000 ticks, and `initDraw`, which draws the loading screen
  (`drawNowLoding()`) and, when loading is done, switches the game to state 4
  with `changeLamulanaThread(4)`. So the loading screen is drawn by this
  thread, not by the first one.
- **Music thread** (`musicThread`): `SDL_Delay()` loop.

That is the "three threads that render": the first thread creates the context,
the system thread draws the loading screen, and the logic thread draws the
game, all with `glXMakeCurrent()` hand-offs of one context.

### What happens under libTAS

Each configuration was run for 25 to 40 s at normal speed, with the
virtual Steam client (see below) and the state of the game read from its
memory: `/proc/<pid>/mem` at the address of the state global (`0x89688c0`,
and `0x89688c4`, set to 2 by `initDraw` when it draws). A small python script
that opens the file, seeks and unpacks a 32-bit word is enough, and it works
because the ptrace scope is 0.

| Configuration | Result |
|---|---|
| default (`sleep_handling=1`) | stuck at frame 0, state 3, `initDraw` never draws |
| `sleep_handling=2` | frames advance (1400 frames in 26 s, the system thread triggers them with its sleeps), 3 of them draws, then a still picture with a few blue marks (checked over 40 s); state 3, `initDraw` never runs (the system thread is starved, see below) |
| `sleep_handling=2` with Idle Threads sync (`game_specific_sync=64`), or native events (`debug_state=2`), or `async_events=3` | same as above |
| `sleep_handling=0` | `initDraw` runs (`0x89688c4 = 2`), but the frame counter stays at 1 (checked 8 s apart): stuck in state 3 |
| `sleep_handling=3` | works, deterministic, see below: state 4, the intro, the menu and the village at frame 1500, 60 fps |
| `debug_state=1` (uncontrolled time), with or without native events | works: state 4, the intro text ("It is where I belong. Children, please help"), 150 to 250 fps, frame counter counts draws |

Reasons, from the traces:

- With the default `sleep_handling=1` only sleeps of the main thread advance
  time, and the main thread is the first thread (it never sleeps) until some
  thread reaches a frame boundary. The game threads wait for `SDL_GetTicks()`
  to move, and it does not.
- With `sleep_handling=2` the system thread (`mySleep()`) becomes the main
  thread and makes frames, but `initDraw` never runs. The loop of that thread
  calls `lamulanaSystemThreadIteration()` (the timer callback when 1000 ms
  have passed, then `initDraw` every time) and `mySleep(3)`. Reading its
  variables from the process: `initDraw` is still registered, its marker
  (`0x89688c4`) is 0 and the thread's own timer (`0x89687ac`) is stuck at
  1016 ms, so it never finishes an iteration. The cause is in
  `DeterministicTimer::addDelay()`: it adds the sleep to the game time and to
  a debt that only the main thread pays, by making frame boundaries (60 per
  real second, so at most 1 s of game time per real second). In this mode
  every sleeping thread adds its duration (the logic thread sleeps 500 ms in a
  loop, the music thread 30 ms, the system thread 3 ms), about 2 to 3 s of
  debt per real second. The main thread, which here is the system thread, stays
  in the `while (addedDelay > maxDeferredDelay) frameBoundary()` loop forever
  (7 stack samples out of 8 in `exitFrameBoundary`) and never runs its own loop.
- The flags of the game are one word (`0x89687dc`, `dsystemFlag(mask, 0/1/2)`
  tests, sets and clears): `0x10` (set at the end of the init of `lamulanaMain`)
  in the stuck runs, `0x14` in the working ones; flag 1 is only set by the
  reset code and flag 8 by save and error code, so they were not the cause.
- The trace of the working (uncontrolled) run shows the two drawing threads,
  with `SDL_GetTicks()` called 56 000 times in 766 frames by the thread that
  draws (a spin on the clock), and 1100 `glXMakeCurrent()` pairs.

### The `sleep_handling=3` mode

Added in `55b694ae`. Design, in `DeterministicTimer`, `transfer_sleep()` and `SDL_PollEvent()`:

- A sleep of a secondary thread calls `waitDeterministicDelay()`: it ends when
  the game time has advanced by its duration, and does not add to the delay.
  The debt that made `sleep_handling=2` starve the system thread is gone.
- 16 empty `SDL_PollEvent()` calls in one frame (`countEmptyPoll()`) count as a
  1 ms sleep. The first thread is a pure event pump that spins on it, and it is
  the only thread that can drive the clock before the loading screen draws.
  Once another thread is main, the pump waits for the next frame instead of
  spinning. The threshold is per frame, so that a game that drains its queue
  once per iteration is not affected. Busy loop detection only counts the time
  functions, so it does not see this loop.
- The main thread waits for the other threads to be idle before and after each
  of its sleeps (`addDelaySynced()`) and each frame boundary, for up to 5 s
  (100 ms for the Idle Threads sync of Wine, which is not enough for loadings).
  This is what makes the number of frames of a loading independent of the speed
  of the machine. Before it, a run under CPU load had 84 non-draw frames instead
  of 89 and another RNG seed (`first_seed` is taken from the time).
- A sleeping thread is registered with its deadline (`waiting_deadlines`), so
  that the main thread also waits for a thread that should wake up but has not
  been scheduled yet, and it wakes up after a frame boundary, not during it, so
  that a savestate does not catch it in the middle of its work.
- A sleep is ended early if the main thread stays blocked on a wait for about
  100 ms, to avoid a deadlock when it waits for that thread. It takes that long
  because the main thread regularly blocks for an instant on a lock or on the
  driver, which would end sleeps at a point that depends on the machine.
- `is_exiting` turns all of this off: time does not advance anymore, so waiting
  threads do real sleeps and the main thread no longer waits for them. Without
  it, the sleeping loops become busy loops and the game takes 5 s per sleep to
  exit, and the movie is not saved in time.

This is a separate mode, and only the code paths above check for it, so that
the Wine Idle Threads sync behaves as before. The mode implies the waits of
that sync, so `game_specific_sync=64` is not needed.

### Results with `sleep_handling=3`

Inputs are read on the logic thread with `SDL_GetKeyboardState()` and the SDL
controller API (`getKeyb()`, `getCont()`), not from the events of the pump
thread, so they do not race with it. Tested with keys from a Lua script
(Return, `z` and space to skip the intro and the menu, then arrows to walk and
jump), which reach the village around frame 1400. Comparison at frame 1500 of
the screenshot and of a dump of `.data` and `.bss` (1.48M words), ignoring words
that are pointers in both runs (allocations differ):

| Compared with a live run | Non-pointer differences | Picture |
|---|---|---|
| Another live run, and one with 16 busy processes at the same time | 0 | identical |
| A run that saves at frame 1400 and loads at 1450 (0.12 s and 0.16 s) | 0 | identical except the FPS of the OSD |
| Playback of the recorded movie, without any live input | 0 | identical except the OSD (`1500/1510`) |

These runs were at normal speed, without fast-forward, on llvmpipe.

Fast-forward (`fastforward=true`) does not change the game state. Frame 1500 has
no non-pointer difference with the run at normal speed, in about 6 s instead of
27 s, and the picture is identical (with `fastforward_render=0`) except for the
FPS of the OSD and the pointer. Longer runs, with random inputs from frame 1500
(walks, jumps, attacks), leave the village for a room with snakes and pick up
coins, so that they use the RNG. All of them are compared with a fast-forwarded
live run, with no non-pointer difference:

| Compared with a live run | Checked at frame |
|---|---|
| Another live run | 9000 |
| A run that saves at frame 7000 and loads at 7500 | 8000 |
| Playback of the movie recorded at that speed | 8000 |

Audio mixing (see [Basics](#basics-that-matter-for-a-native-game)) was compared
with encodes, whose decoded audio and raw video were hashed. `audio_mute=true`
with an encode still mixes, because encoding forces it, without playing anything
on the speakers. Over 1510 frames with inputs, two runs at normal speed and one
fast-forwarded have the same audio and the same video on all frames. So does the
audio of a recorded movie and of its playback. Mixing does not change the game
state (no non-pointer difference at frame 1500 with a run without mixing). Over
3800 fast-forwarded frames with the random inputs, two runs have the same audio
and video. The audio is not silent (-15 dB on average).

A run with 16 busy processes reached frame 7786 before the 30 s limit, and its
trace is identical to the live run up to there (its memory was not compared).
No run went past frame 9000, and past frame 1510 nothing was compared with a run
at normal speed, which would take about 150 s.

### Making a movie

- A movie stores the framerate, the initial times, the time-tracking, the
  controllers and the mouse, which are enforced when it is loaded. It also stores
  `sleep_handling`, which is not enforced: libTAS warns when playing the movie
  with another value (a dialog, and on stderr, as `-n` shows no dialog), except
  with "Don't enforce movie settings" or for older movies that don't have it.
  `virtual_steam` is not stored, so it must be given with the movie.
- All tests started without any file of the game, in a private `XDG_DATA_HOME`.
  The game keeps `config.ini` and `save/` in `$XDG_DATA_HOME/nigoro/la-mulana`,
  and reads what is there: "Prevent writing to disk" stops writes, not reads.
  A movie made with existing files is not expected to sync without the same
  files (not tested). `XDG_DATA_HOME` also moves the data directory of libTAS,
  including `lib_i386`, if set for libTAS and not only for the game.
- Avoid inputs on frames 280 to 283, see Open problems.

### Logs were lost: the game reopens stderr

libTAS wrote its log with `fputs(..., stderr)`. The game does
`freopen64("log-err.txt")` on stderr in `main()`, so after the first 700 lines
(the ones before the `freopen`) the log went into the game's file, which stays
in memory with "Prevent writing to disk": the log looked frozen at frame 0 and
the runs looked stuck while frames were advancing (the libTAS window showed
frame 1400 with a log that ended at frame 0). The library now keeps its own
copy of the original stderr (`F_DUPFD_CLOEXEC` in a constructor of
`logging.cpp`) and writes the log there. This affects any game that
reopens or closes its stderr. In the traces, log lines carry the thread id
(`t:<tid>`, with an `M` suffix for the main thread), which is how the threads
above were told apart.

The same logging change had a deadlock: to know if the log goes to a terminal,
`debuglogfull()` called the hooked `fileno()`, which takes the lock of the
savefile list, and `SaveFileList::openSaveFile()` already holds it while
`SaveFile::open()` logs. Any game that opened a savefile with `INFO` logs enabled
froze; La-Mulana stayed on a black screen in `createNandArea()` while frames kept
advancing (the stack is the giveaway, `SaveFile::open` then `debuglogfull` then
`fileno`). `GlobalNoLog` only disables logging, not the hooks, so it needs
`NATIVECALL` (fixed in `55b694ae`).

### Steam

`main()` calls `SteamAPI_Init()` and shows a message box when it fails
("Steam must be running to play this game" was reported by the user). Use
`virtual_steam=true` to avoid needing the client. The 32-bit
`libsteam_api.so` of the game is what the virtual client replaces.

### Not done / not checked

- Only a few rooms near the village were played (9000 frames at most), with
  random inputs: no boss, no save with the in-game tablet, no reload of a save.
- A controller: only the keyboard was tested.
- Playing the audio on a real device (`audio_mute=false` was not used, to keep
  the tests silent). It only sends the mixed samples to ALSA.
- A real GPU (`opengl_soft=false`).
- Whether the native events setting matters for input in the uncontrolled run
  (the page says it is needed; the game runs without it).

## sdl2-compat and sdl12-compat

Fixed in 4cc32a10 for sdl2-compat.

`sdl2-compat` provides `libSDL2-2.0.so.0` and implements it on top of `libSDL3`.
Its constructor loads SDL3 with `dlopen(RTLD_LOCAL)` and all its functions with
`dlsym(handle, "SDL_...")`. libTAS expected one version of SDL per game, so a game
crashed at startup (`X_CreateWindow BadValue`, a window of size 0):

- Our `dlsym()` returned our hooks for these names, so that the SDL3 functions of
  sdl2-compat came back into libTAS.
- SDL3 reads `SDL3_DYNAMIC_API` and calls our `SDL_DYNAPI_entry()` with API version
  2, which overwrote the table of original functions, and the game was
  treated as an SDL3 game: SDL2 arguments of `SDL_CreateWindow()` were read as SDL3
  ones.

Design choice: such a game is an SDL2 game, sdl2-compat is its SDL2 library, and
SDL3 stays unhooked, like the internals of the regular SDL2 library. What is below
SDL3 (X11, OpenGL, time) is still hooked. `dlsym()` returns the real function when
`libSDL2-2.0` looks up an `SDL_` symbol that resolves to `libSDL3`, which also
detects sdl2-compat (`isSDL2Compat()`). `SDL_DYNAPI_entry()` then fills the table of
SDL3 with its own functions. A real SDL3 game is not affected.

`WAYLAND_DISPLAY` does not matter, even if SDL3 prefers Wayland, as libTAS already
clears it for the game.

SDL3 calls `nanosleep(10ms)` inside `SDL_CreateWindow()` (2 calls) and
`SDL_CreateRenderer()` (3 calls), where the regular SDL2 library doesn't sleep.
These added non-draw frames, which shifted the inputs and desynced a movie recorded
with the regular SDL2 library. A sleep called from `libSDL3` now only sleeps, without
adding to the game time. In case SDL3 is waiting for a timeout, sleeps of the main
thread count again after 100 calls in the same frame, to prevent a softlock.

Checked with sdl2-compat 2.32.74 and SDL 3.4.20: `simplestgame` and
`lsdl2srb2legacy` with the OSD and inputs, the same picture at frame 450 over two
runs, and with a savestate (save at 300, load at 400). A 2777-frame movie of
`lsdl2srb2legacy` recorded with the regular SDL2 has no differing pixel at frame 900
between both libraries; the rest of the movie was not compared.

32-bit, with lib32-sdl2-compat 2.32.74 and lib32-sdl3 3.4.18: `simplestgame` built
with `-m32` has inputs, the OSD, the same picture over two runs and with a savestate,
and only the OSD differs from the regular 32-bit SDL2 at frame 200. La-Mulana and
Shovel Knight are not concerned: they bundle their own SDL2 through their `RPATH`.

`sdl12-compat` provides `libSDL-1.2.so.0` on top of a private `libSDL2`, which can
itself be sdl2-compat, so that a game can load three SDL libraries. It uses the same
design: the game is an SDL1 game, `dlsym()` returns the real function when
`libSDL-1.2` looks up an `SDL_` symbol in `libSDL2-2.0` (`isSDL12Compat()`), and
`SDL_DYNAPI_entry()` doesn't hook this SDL2. Without this, the game aborted in
`ImGui::NewFrame()`: sdl12-compat presents with OpenGL inside `SDL_SetVideoMode()`,
and this swap ran a frame boundary with `RenderHUD_GL`, which created the ImGui
context. The next `SDL_Flip()` then used the base `RenderHUD`, which starts ImGui
frames without ever rendering them. Now `glXSwapBuffers()` and `eglSwapBuffers()`
called from these private libraries (`isSDLCompatInternal()`) only swap, and their
sleeps don't count either.

libTAS sets `SDL12COMPAT_OPENGL_SCALING=0`: otherwise the OpenGL of the game goes
to a framebuffer of sdl12-compat, copied to the window at the swap, over our OSD.
Nothing draws the OSD for an SDL1 game using surfaces (`SDL_Flip()`), as with the
regular SDL 1.2.

Checked with sdl12-compat 1.2.68 on sdl2-compat, on `simplestsdl12game` (inputs, same
picture over two runs and with a savestate) and an OpenGL program (OSD). No
comparison with the regular SDL 1.2 library, which is not available here, so
movies recorded with it are not checked. There is no 32-bit package of sdl12-compat
in the repositories, so 32-bit is not tested.

To compare with the regular SDL2 library without uninstalling sdl2-compat, extract an
`sdl2` package from `/var/cache/pacman/pkg` and export `LD_LIBRARY_PATH` to its
`usr/lib` when starting libTAS. Check `/proc/<pid>/maps` of the game to be sure.

## SDL3 games

Checked on SRB2 Legacy (SDL3 3.5.0 from `sdl3-git`, SDL3_mixer 3.2.4) and Moon
Child FE (SDL 3.4.10 built in, reached through `SDL_DYNAPI_entry()` like a
system SDL3). Both run, take keyboard inputs, give the same picture over two
runs, and the same picture after a savestate is saved and loaded (SRB2: save at
frame 450, load at 550, same picture at 750 as a run without savestates;
Moon Child FE: save at 600, load at 850, same at 1000). Both have audio in an
encode. SRB2 Classic passes the same checks (save at 450, load at 550, same
picture at 800).

### Audio streams

An SDL3 `SDL_AudioStream` only converts audio: the game puts samples in one
format and gets them in another. libTAS returned its own `AudioSource` as the
stream, which converted nothing, and `SDL_GetAudioStreamData()` kept returning
the first buffer that was put, without consuming it:

- Moon Child FE mixes into a stream that it only uses to convert, then puts the
  result in the stream of the device: its audio was the first buffer, silent,
  for the whole game (and the queue of the converter grew forever).
- SDL3_mixer creates a stream for each track and stores data in the
  properties of the stream: `SDL_GetAudioStreamProperties()` was not hooked,
  so real SDL read our `AudioSource` as its own struct and crashed in
  `MIX_CreateTrack()`. Its mixing callback is set with
  `SDL_SetAudioStreamGetCallback()`, which was a stub, and it reads the output
  format with `SDL_GetAudioStreamFormat()`, which did not fill `dst_spec`
  (a random channel count crashed in `MIX_VBAP2D_Init()`).

Now every stream is a real SDL stream: all the functions that only touch the
stream (data, formats, gain, channel maps, locks, callbacks, properties) are no
longer hooked. libTAS only emulates the devices: binding a stream to one of our
devices creates a `SOURCE_CALLBACK` source that pulls the converted samples with
the real `SDL_GetAudioStreamData()` when the audio is mixed at the frame
boundary, in chunks of the SDL device size (1024 frames up to 48 kHz). Getting
the samples calls the get-callback of the stream when it runs short, as the
audio thread of SDL does, but at a deterministic time. The device sets the
output format of a bound stream, and `SDL_SetAudioStreamFormat()` ignores a new
output format for a bound stream. `SDL_OpenAudioDeviceStream()` opens a device,
creates a real stream bound to it and sets the callback as the get-callback;
the device starts paused, as in SDL. The streams that SDL3_mixer creates for
its tracks are plain converters, as in SDL.

The mixing callback unlocks the audio context while it calls SDL, as the
previous SDL3 callback code did, because game callbacks may call our audio
functions. A stream destroyed by another thread while the main thread mixes
it would delete the source in use; no game seen does that.

### Other problems

- `sdl3::SDL_SetWindowFullscreen()` called `libtas::sdl3::SDL_GetPrimaryDisplay()`,
  a weak declaration without a definition, so a null pointer, when no fake
  screen resolution is set: SRB2 crashed in its main loop. It also returned
  `0`, which is a failure in SDL3.
- Fullscreen: SDL3 games get no native SDL event (`pushNativeSDLEvents()` only
  handles SDL1 and SDL2), and SDL3 resizes a window asynchronously. Moon Child FE
  creates a 640x480 window, switches to desktop fullscreen and only updates its
  viewport from `SDL_EVENT_WINDOW_ENTER_FULLSCREEN`,
  `SDL_EVENT_WINDOW_RESIZED` and `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED`: it drew
  640x480 in the bottom-left corner of the resized window. The hook now pushes
  these events in our queue, and `SDL_GetWindowSizeInPixels()` returns our size
  like `SDL_GetWindowSize()` (high pixel density windows are disabled).
- SRB2 forks at startup (`I_Fork()`, for its crash reporter): the parent only
  waits, and the child runs the game. A forked process runs native under libTAS,
  so the game ran on the real clock without frame boundaries. Use `-nofork`, as
  the SDL2 configs did.
- SRB2 sleeps until 0.2 ms before the next frame, then spins on
  `SDL_GetPerformanceCounter()` (`I_SleepDuration()`): it stopped at frame 142.
  Set the time-tracking of `SDL_GetPerformanceCounter()` (100 works, like the
  SDL2 configs, which track `clock_gettime()` monotonic), from the command line
  with `-s main_gettimes_threshold.sdl_getperformancecounter=100`.
- SRB2 Classic asks for `SDL_GetCurrentDisplayMode(0)` before creating its
  window (no display yet). SDL returns NULL, and our hook dereferenced it.
  `SDL_GetDesktopDisplayMode()` also kept the mode of its first call, in a
  `static` initialized once.
- SRB2 Classic draws with `SDL_UpdateWindowSurface()`, which only had an SDL2
  path: its hook and `ScreenCapture_SDL2_Surface` called SDL3 through
  `ORIG_SDL2_CALL`, that is the SDL2 indices in the SDL3 table, and crashed.
  The hook now flags `SDL3_SURFACE` and calls SDL3, and
  `ScreenCapture_SDL3_Surface` copies the window surface (SDL3 surfaces have a
  different struct, a pixel format value instead of a pointer).
- SRB2 Classic creates a 320x200 window and calls `SDL_SetWindowSize()` with the
  size of the display. SDL3 resizes asynchronously: the X window changed, but
  SDL only updates its size and recreates the window surface when it processes
  the window events, which never happens under libTAS. The game kept drawing a
  320x200 surface in a big window. The hook now calls `SDL_SyncWindow()` after
  the resize.
- SRB2 Classic looks for a UPnP gateway at startup (miniupnpc): the internet is
  allowed by default (`debug_state` bit `16`), so it finds the router. This does
  not change the runs; `-s debug_state=0` blocks it. It writes its config and
  logs in `$HOME/.srb2classic`: give it a scratch `HOME` (it ignores
  `XDG_DATA_HOME`).

### Windowed mode

The SRB2 forks are windowed with `-win`. Moon Child FE has no command-line
option: "FULLSCREEN" in its settings menu (and Alt+Enter, or keypad Enter) is
saved in `mc_opts.dat` in its writable directory (`$XDG_DATA_HOME/MoonchildFE`),
14 little-endian 16-bit values, the second being the fullscreen flag. Without
the file the game starts fullscreen.

All three run windowed without any libTAS change: Moon Child FE keeps its
640x480 window and calls `SDL_SetWindowFullscreen(false)`, SRB2 Legacy resizes
its window to 1280x800 and SRB2 Classic to the size of the display. Moon Child FE
windowed takes inputs, gives the same picture over two runs and after a
savestate, and has audio.

Leaving fullscreen kept the window at the size of the screen, because the hook
only resized the window when entering fullscreen. SDL restores the size of the
window before fullscreen, and applies the size given by `SDL_SetWindowSize()`
while fullscreen when leaving it: the hook now does the same, and sends the
resize events. Checked with Alt+Enter twice in Moon Child FE (640x480 again,
picture scaled). The SDL2 hook still does not restore the size.
- A non-draw frame at startup in SRB2 Legacy (not in its SDL2 build): SDL3
  waits for the window manager with 10 ms sleeps where SDL2 blocks on an X
  event, once in `SDL_CreateRenderer()` and twice in `SDL_SyncWindow()` (called
  by the game in `SDLSetMode()`). The 30 ms were added to the game time, more
  than a frame at 35 fps. Sleeps called from inside `libSDL3` now only sleep,
  like those of sdl2-compat (same limit of 100 per frame of the main thread).
  The delay functions of SDL are hooked (`SDL_DelayPrecise()` was not), so these
  are only the waits of SDL. Found with a backtrace of each sleep that adds
  time on frame 0 (`printBacktrace()` in the `nanosleep()` hook). Moon Child FE
  still has one non-draw frame: its SDL3 is linked statically, so the sleeps of
  SDL come from the game binary.
- SRB2 Legacy crashed at startup with `audio_disabled`: `open_audio_device()`
  returns -1, stored in an unsigned `SDL_AudioDeviceID`, so
  `SDL_OpenAudioDeviceStream()` indexed the devices with it (ddc01141).
- The system SDL3 (3.5.0) has more functions than `SDL3_dynapi_procs.h`
  (`The game loaded more functions that intended`): the extra functions are not
  hooked. Nothing used by these two games was missing.

## GameMaker games

Sonic XG (Time Attack Preview 1.2) is a GameMaker runner with the game data in
`usr/bin/assets/game.unx`; run `usr/bin/Sonic_XG` of the extracted AppImage
from `usr/bin`. libTAS recognizes it (`GameMaker Studio game detected`) and
adds the time-tracking of the monotonic `clock_gettime()`. It needs nothing
else: no SDL, it draws with GLX, reads the keyboard from X events and the
joysticks from `/dev/input/js*`, and plays its audio with OpenAL Soft, which
falls back to ALSA because the PulseAudio mainloop hooks fail on purpose (the
game prints `Failed to create a PulseAudio mainloop`, which is expected).

Checked: the intro is skipped with Return and the game reaches Final Fall
Zone around frame 1250 (mashing Return from frame 100), two runs with the same
inputs give the same picture at frame 1450, a savestate saved at frame 1260
and loaded at frame 1320 gives the same picture at frame 1400 as a run
without it, and an encode has the audio. Not checked yet: a full movie,
joystick input, the game's own replays (it has a floating point resync file,
`.sync`, for them), fast-forward.

Problems found:

- Every sleep of the game logged `No SDL versions were detected!`: the check
  for the internal waits of SDL3 (ac3ef5d0) called `get_sdlversion()` first,
  which never caches a failed detection, so it ran three `dlopen()` and an
  error log at each sleep (20 000 lines in 25 s). The caller library is now
  checked first.
- Without a window manager (the test display), the X focus is `PointerRoot`,
  and `GameEventsXcb::haveFocus()` queried the tree of window 1, printing
  `Could not get xcb_query_tree, X error` about 50 times per second. It now
  takes the window under the pointer for `PointerRoot`, and no window for
  `None`. Not specific to this game.
- The game saves in `$HOME/.config/Sonic_XG` (`SavePrePend` in its output),
  ignoring `XDG_CONFIG_HOME`: test with a private `HOME` too, or the game
  writes over the real `options.txt` and `times.txt` when it quits.
- Without fast-forward it runs at 60 fps, so a 30 s test reaches about frame
  1500: skip the intro by mashing Return from frame 100.
- A `libtas.so` of v1.4.8 built with LTO (`-flto`) leaves the game stuck at
  frame 0, using a full CPU, with `We detected some softlocks` warnings and no
  window. The Arch AUR package is built with makepkg's default `lto` option, so
  it failed even though v1.4.8 built without LTO works (a first bisect over
  v1.4.8..master without LTO was meaningless for this reason). Only the library
  matters: the packaged program works with a non-LTO library. A bisect with LTO
  builds found the fix, upstream f29fca45 (#749): `Global::shared_config` and
  `Global::game_info` were dynamically initialized globals, and with LTO their
  initializer ran after the library constructor had received the settings from
  the program, resetting them to the defaults (probably losing the
  `clock_gettime()` time-tracking that GameMaker games need, not checked).
  They are `constinit` since. `next` and upstream master built with LTO work.

Reading the game state from Lua (for a HUD script, kept outside the repo).
The build is YYC (no `CODE` or `VARI` chunk in `game.unx`, the game code is
compiled into the executable), and the executable is not PIE, so these
addresses are fixed for this build:

- The C++ RTTI is kept in the stripped binary: the `CInstance` vtable
  (`0xfa2fc0`) is found from the `9CInstance` typeinfo, and a scan of a memory
  dump for it lists every instance.
- `CInstance`: `+0x08` variable map, `+0x88` `CObjectGM*`, `+0xb4` id, `+0xb8`
  object index (the order of the `OBJT` chunk, `obj_player` is 124), `+0xec`
  and `+0xf0` x and y (float), then xstart, ystart, xprevious, yprevious,
  direction, speed, friction, gravity direction, gravity, hspeed, vspeed
  (unused by this game) and the bounding box.
- The variable map is `{int size, used, mask, _; elements*}`, elements are
  `{RValue*, int key, uint hash}` with `hash = key + 1` and linear probing.
  `RValue` is `{8 byte value, int flags, int kind}` (kind 0 real).
- YYC keeps a table of `{const char* name, int64 id}` for the instance
  variables (`0x14d7270`, 1499 entries, `spindash_rev` is 101198).
- The object hash map is pointed by `0x157e040`: `{buckets*, int mask, int
  count}`, a bucket is `{first, last}` of nodes `{prev, next, int key,
  CObjectGM*}`. `CObjectGM` has its name at `+0x0` and its instance list at
  `+0x50` (nodes `{next, prev, CInstance*}`).
- Player variables: `x_speed`, `y_speed`, `ground_speed`, `spindash_rev`,
  `state` (0 on the ground, 4 crouching, 5 spindash, 21 the fall at the start
  of Final Fall).
- To find a pointer chain from static memory, dump the writable mappings of
  the paused game (`/proc/<pid>/mem`) and search backwards from the target
  with numpy; prefer structural roots (hash maps of the runner) to the many
  incidental chains.

## Regression check of the changes for La-Mulana

Old build (the commit before) against new build, two runs each at normal speed
with the default sleep handling, comparing the draw/non-draw list and a screenshot
at a fixed frame:

| Program | Frame | Result |
|---|---|---|
| `glxgears` | 300 | same frames, picture differs only in the FPS of the OSD (also between two old runs) |
| `simplestgame` (no window) | 300 | same frames |
| `lsdl2srb2legacy` (menu inputs, `-opengl`) | 640 | same frames, no differing pixel in the whole display |
| Boshy (Wine, private prefix, menu inputs) | 800 | same frames, no differing pixel, with and without Idle Threads sync |

The old build needed `logging_level=2` for these comparisons, because of the
deadlock on savefiles above: at the level 3, it froze `lsdl2srb2legacy` at frame
587 (`G_SaveGame()`), and Boshy never reached its first frame. Also, a savestate
of `lsdl2srb2legacy` (save at 520, load at 570) gives the same picture at frame
640. Sonic Generations, the main user of Idle Threads sync, was not run.

## Pointer warp on Xwayland

"Warp mouse to center" (`mouse_warp`, with relative mouse mode) reads the pointer
and warps it to the center of the game window on each frame, from the libTAS
program. This is independent of the game, so it also concerns Windows games.

- `xcb_warp_pointer()` was only buffered, then sent with the next request: the
  `haveFocus()` of the next frame, just before the pointer is read. So the game
  always got a motion of 0, on any X server. `warpPointer()` now flushes.
- Xwayland only honors a warp while the cursor is hidden: it locks the Wayland
  pointer with `zwp_locked_pointer_v1` and feeds relative motion to the X pointer
  (`xwl_seat_emulate_pointer_warp()` returns if `x_cursor` is set). With a visible
  cursor, the warp only changes the position of the X pointer until the next real
  motion, so that the position read after it is fake and the deltas are wrong. A
  game can't hide the cursor, as we noop `XDefineCursor()`.
- So on Xwayland (`XWAYLAND` extension present, nothing changes on a real X server),
  `KeyMappingXcb::capturePointer()` grabs the pointer with a blank cursor and
  `confine_to` the game window. Warps then work for any client, not only the owner
  of the window. Design choices:
  - The cursor is an argument of the grab, instead of `XDefineCursor()` on the game
    window, so the server restores everything when the grab ends, including if
    libTAS is killed (checked with SIGKILL). An empty cursor counts as hidden:
    `mi` turns it into `NullCursor`. `XFixesHideCursor()` also works but hides
    the cursor on all the windows of the screen, including the libTAS UI.
  - The confinement is needed: without it, a motion that goes past the window edge
    in a single frame destroys the warp emulator and the pointer escapes for good.
  - `GameLoop::updatePointerCapture()` holds the pointer only when the game is
    running, has the focus and inputs are not read from a movie. Otherwise the
    libTAS UI could not be reached.
  - A frame advance while paused does a short grab, warp and ungrab: Xwayland gives
    the warped position as `set_cursor_position_hint`, used when the lock ends, so
    the real pointer moves to the center. The hint is optional for the compositor.
- Checked with `simplestgame` on niri + xwayland-satellite, rootful Xwayland on
  niri, and Xvfb: the sum of the deltas seen by Lua matches the motion sent
  (Xvfb only checks the flush, as it does not grab). Not checked on GNOME, KDE,
  a physical mouse, or a Windows game.
- A single motion larger than the window is not limited to the window: it was only
  limited by the screen size (959 for a center at 320 on a 1280 wide screen), and
  the pointer stays held. Why the confinement does not limit it here, while it does
  in a small Xlib test, was not investigated.

## Pointer position outside of X11 windows

Rootless Xwayland only knows the position of the pointer on its windows. Elsewhere,
`XQueryPointer()` keeps returning the last position and success. When the pointer is
over another X window, it even returns coordinates relative to that window, as
xwayland-satellite places all windows at (0,0) of the root. A game then gets wrong
positions, instead of the ones outside of its window that it gets on a real X server.

There is no common Wayland way to get the position, but most compositors have one.
`src/program/pointer/` has an implementation of `GlobalPointer` for each, selected by
`mouse_outside_source` (0 disabled, 1 automatic, 2 image capture, 3 KWin, 4 Hyprland,
5 screencast), and only used on Xwayland (`XWAYLAND` extension):

| Compositor | Way | Tested with |
|---|---|---|
| niri >= v26.04-276, cosmic-comp, sway and wlroots, Wayfire, Hyprland | `ext_image_copy_capture` cursor session on each output (`SOURCE_IMAGE_CAPTURE`) | libTAS on niri-git and cosmic-comp, own client on a real niri-git session; sources only for the others |
| KWin 6.8 | Script loaded over D-Bus, calling us on `workspace.cursorPosChanged` | libTAS |
| Hyprland | `/cursorpos` on `.socket.sock`, in a new connection each time | Fake socket only; sources |
| Mutter 51, gnome-shell, niri 26.04 | `org.gnome.Mutter.ScreenCast` with `cursor-mode=2`, read from `SPA_META_Cursor` | libTAS on Mutter; own client on gnome-shell, on a nested niri-git and on a real niri-git session |

Design choices:

- The screencast session is stopped with `Session.Stop` when we are done. Mutter ends
  it when our D-Bus connection closes, but niri keeps it, listed as inactive in
  `niri msg casts`.
- The screencast is never picked automatically: it is a real screencast, with a cost,
  and users may be notified. A shell extension is not used on GNOME, as it needs a new
  login to be loaded. `org.gnome.Shell.Eval` returns `(false, '')` outside of
  `--unsafe-mode`.
- The screencast only offers formats without a modifier, to get shared memory buffers.
  We don't look at the images, and with modifiers niri 26.04 stopped the cast (`wrong
  modifier choice type`): when a single modifier is common with us, it gets one value
  instead of the list that it expects. This only shows on a real session.
- A cursor session on a window source is useless: the protocol sends no position for a
  cursor outside of the source. So we use the outputs.
- No backend gives the position of the window. `PointerCalibration` compares the
  position from the compositor with the one from Xwayland while the pointer is on the
  window, and measures a scale and an offset for each axis. So nothing depends on how a
  compositor exposes windows, and Xwayland scaling should be handled.
- We can't rely on the output transform: on the same flipped winit output, niri reports
  the top-left as (64,40) and cosmic-comp as (64,760). Measuring a negative scale
  handles this, but not a rotation by 90 degrees.
- The child of the root in `xcb_query_pointer()` tells if the pointer is on the game:
  it is the top-level of the window under the pointer, or 0 when it is on no X window
  (Xwayland resets the sprite trace in `sprite_check_lost_focus()`). This is not enough:
- Xwayland can keep saying that the pointer is on the window with a stale position, so
  a sample is only used if Xwayland moved when the compositor did (seen on rootful
  Xwayland). Before any motion it also gives a meaningless position that it says is on
  the game, so samples are only used after seeing it move. Otherwise, one bad sample
  breaks all positions outside of the window.
- Staleness is "on some axis, the compositor moved and Xwayland did not, since they
  last agreed, for 3 reads". Only whether each axis moved is compared, as the scale
  and the direction of an axis may not be known yet. A first version compared with
  the compositor position at the last Xwayland motion, which broke on Mutter: the
  screencast is a frame behind Xwayland, so its catch-up looked like a lost pointer
  and every later position was stale.
- The first sample may be taken while the pointer moves, and then pair positions of
  different times (a 3 px offset on Mutter). It is kept until the first sample taken
  at rest, and the check that rejects samples where only the compositor moved only
  compares with samples taken at rest, or that bad sample would block all others.
- A sample is trusted once the offset between the compositor position and the
  Xwayland position has not changed for 100 ms, whether the pointer moves or not.
  Requiring the pointer to rest for 150 ms broke on SRB2 on a real session: the game
  resized its window after starting, and the pointer never rested on it again, so
  every position outside of the window kept the old offset (off by (800,440)). When
  both follow the pointer, the offset stays the same, and a pair from different
  times shows as a jump in it.
- libTAS only takes inputs while the game window has the X focus. With
  `focus-follows-mouse` (niri), moving the pointer over another window sent no inputs
  at all, the mouse being (0,0), which looked like this feature not working on a real
  session. The `mouse_read_unfocused` setting (off by default, "Read mouse position
  when the game is unfocused") makes an unfocused game still get the mouse position in
  absolute mode, but no keys or buttons, so that what is typed elsewhere never reaches
  it (`GameLoop::buildInputs()`). It is not tied to Xwayland, as focus can follow the
  mouse with X window managers too.
- Queries never block for long. Wayland and D-Bus events are read without waiting, and
  Hyprland is given 10 ms before reusing the last position.
- `mouse_warp` does not use this: while we hold the pointer, it can't leave.

Limits: a window moved while the pointer is outside keeps the old offset until the
pointer comes back. A scale needs two trusted samples at least 64 pixels apart, and
until then it is assumed to be 1. Clicks outside
the window still go to what is under the pointer. Hyprland only gives the cursor session
if `ecosystem:enforce_permissions` allows it, but its socket does not need this.

Testing: a niri nested in headless weston only offers the Mutter D-Bus interfaces with
`debug { dbus-interfaces-in-non-session-instances; }` in its config, run inside its own
`dbus-run-session`. With shared memory buffers, its screencast then works even without
a GBM device.

Not done:

- Several monitors are only implemented, not checked: the session of each output and
  `zxdg_output` for the image capture, `GetCurrentState` for the screencast. Rotated
  outputs are not handled.
- Weston: `pointer_position` is only in its test plugin (`weston-test.so`), which is
  not installed. It would need a plugin of ours passed with `--modules`, so that rootful
  Xwayland is the answer there.
- WSLg, an idea not tried, as it needs a Windows machine. WSLg runs a Weston with the
  RDP backend, and `WSLGd` hardcodes its arguments (`--backend=rdp-backend.so
  --modules=wslgd-notify.so --xwayland`), so no plugin. Pointer input only comes from
  mstsc over RDP while the pointer is on one of its windows, so nothing on the Linux
  side can know the position. But the Windows host knows it, and WSL can start Windows
  programs (`WSL_INTEROP` being set is also how to detect it):
  - Build a small `libtas-cursorpos.exe` with mingw, as we already do for the xinput
    dlls, that prints `GetCursorPos()` when asked on stdin, and start it once so that
    each query is only a pipe round trip. PowerShell would work to prototype, but takes
    about a second to start.
  - This gives Windows virtual screen coordinates. `PointerCalibration` should cope with
    WSLg scaling as with any compositor, which is the first thing to check, along with
    `GetPhysicalCursorPos()` on displays with different DPI, and whether window moves on
    the host are seen as often as the calibration needs.
  - The helper has to live somewhere Windows can execute, and interop can be disabled
    (`[interop] enabled=false` in `wsl.conf`), so it must fail quietly.

## Anylinux AppImage

The CI builds an AppImage with [quick-sharun](https://github.com/pkgforge-dev/Anylinux-AppImages),
which bundles everything the program needs including glibc
(`.github/anylinux/`). Choices that are specific to libTAS:

- `libtas.so` and `libtas32.so` are loaded in the game, with the glibc and
  libstdc++ of the system. Built on Arch, they need glibc 2.43 and no game would
  start on older systems. So they are built apart in AlmaLinux 8 (glibc 2.28,
  supported until 2029) with gcc-toolset-14, which links statically what is
  missing from the old libstdc++. `build-library.sh` fails if they need a newer
  glibc or libstdc++ than the ones of AlmaLinux 8. The hooks exported are the same
  as the ones of a build on a recent system (compared with `nm -D`).
- They are linked with `--exclude-libs,ALL`, otherwise the static parts of
  libstdc++ are exported and replace the ones of the game.
- They are copied in the AppImage after quick-sharun, which must not see them:
  it would patch their paths and bundle their dependencies.
- quick-sharun replaces `/usr/share` and `/usr/lib` in the program by links to the
  AppImage, without an option to disable it. For libTAS these are paths of the
  system, given to games (lavapipe driver), or inside downloaded packages, so
  `make-appimage.sh` puts the original program back.
- `anylinux.so`, preloaded in the program, removes the variables that point to
  the AppImage (including `LD_PRELOAD`) when a program of the system is run.
  Ours is not affected because it is set in the command given to `sh -c`.
- Checked on aarch64 in an AlmaLinux 8 root: a game starts with `libtas.so`, the
  libc and libstdc++ of the system, and a deterministic time.

`-n` runs in a fresh home don't ask about downloads, and download nothing. Before
the merge of upstream (January 2027) they waited on that question, so add
`-s allow_downloads=0` when running an older build. The same merge removed `-t`
(use `-n -s prevent_savefiles=false`).

## Installing alongside the original libTAS

Everything shared by the two programs has another name here:

- The command, desktop file, icon and deb packages are named `Chaotic-libTAS` or
  `chaotic-libtas`. The libraries and Windows dlls keep their names, but are in
  `/usr/lib/Chaotic-libTAS/`. The program must look there first: the
  `libtas.so` next to it in `/usr/bin` is the one of the original.
- The settings are in `~/.config/Chaotic-libTAS`, the data in
  `~/.local/share/Chaotic-libTAS`. libTAS removes old savestates when a game
  starts, so sharing the data would break the other program.
  - On the first run, `ImportDialog` offers to copy the settings, without the
    paths that lead to the data of the original, and the `movie`, `steam`,
    `lib_i386` and `lib_amd64` data. Proton prefixes can take gigabytes, so they
    are moved instead, if the user agrees.
  - `import_asked` in `libTAS.ini` records the answer. Non-interactive runs (`-n`,
    `-t`) don't ask and import nothing.
  - A data directory chosen by the user in the original is kept, so both programs
    then share it: don't use both at the same time for the same game.
- The sockets and temporary files in `/tmp` have other names, so both can run a
  game at the same time.
- The movie format is the same.

## Testing and debugging

- A memfd that the game uses without mapping it all is copied in memory before
  saving a state (`saveMemfdContents()`), and written back after loading. Fully
  mapped ones are saved with the memory, and savefiles in their own areas.
  Upstream only restores the offset (checked at b23d8c01), so its own test
  `memfd_state` fails there.
- Software rendering selects lavapipe with `VK_LOADER_DRIVERS_SELECT` (upstream)
  and, for loaders that ignore it, with `VK_DRIVER_FILES` and `VK_ICD_FILENAMES`
  listing the files found. Keep this fallback when merging upstream.
- The unit tests of upstream (`tests/`) are built with
  `-DLIBTAS_BUILD_TESTS=ON` and run with `ctest` in the build directory. Each one
  is a small SDL2 program run by libTAS with a Lua script, and its output is
  compared with `tests/outputs/`. They need an X server. The script deletes each
  test program after running it, so build again before running `ctest` again.
  The CI runs them on x86_64 and aarch64, without `memfd_state`.
- Recreating an exited thread without `CAP_CHECKPOINT_RESTORE` uses `clone()`.
  The aarch64 wrapper in assembly never set the new stack and crashed; it now
  calls glibc `clone()` as on x86_64. The test `thread_restore` covers it.
- To test `mouse_outside_source`, run libTAS in absolute mouse mode and log
  `input.getMouseCoords()` from Lua while moving the pointer. A compositor can be nested in
  the private niri (`cosmic-comp`), or use its own input: `kwin_wayland --virtual
  --xwayland` with `org_kde_kwin_fake_input` and `KWIN_WAYLAND_NO_PERMISSION_CHECKS=1`,
  `mutter --headless` with `org.gnome.Mutter.RemoteDesktop` (its Xwayland needs
  `XAUTHORITY=$XDG_RUNTIME_DIR/.mutter-Xwaylandauth.*`). Use `dbus-run-session`.
  `kwin_wayland --wayland-display` crashes on the headless weston, and niri can't start a
  screencast when nested (`no GBM device available`). With a fake input device, Qt 6 crashes
  in `xi2HandleDeviceChangedEvent()`: set `QT_XCB_NO_XI2=1`.
- Pointer behavior can be tested on the real stack without touching the pointer of
  the session or showing a window: `weston --backend=headless --renderer=gl
  --socket=X`, a private `niri -c cfg -- cmd` with `WAYLAND_DISPLAY=X` and without
  `NIRI_SOCKET`, and a client moving the pointer with `zwlr_virtual_pointer_v1`.
  Nesting niri in the session on a hidden workspace is too slow, as it gets no frame
  callbacks. An `XGrabPointer()` from another client tells if the pointer is held
  (`AlreadyGrabbed`). Traps: a server where no client has defined a cursor has it
  hidden (`CursorVisible`), so warps seem to work; absolute virtual pointer motion
  escapes a lock on niri, unlike a mouse; the first `xdotool key` was lost under
  xwayland-satellite (not on rootful Xwayland), so send a throwaway key first;
  `xdotool search` finds nothing under xwayland-satellite, use `xwininfo -root -tree`.
- A crash at exit of `lsdl2srb2legacy` was on SIGTERM only (10 runs out of 15): its
  handler runs `I_Quit()`. The signal interrupted the real sleep of
  `exitFrameBoundary()`, which is a native section, so the whole shutdown ran in
  native state, and the Mesa llvmpipe threads were joined with the real
  `pthread_join()`, but all our threads are detached by `pthread_create()`. This
  read a freed stack, or corrupted the heap (`unlink_chunk` at the exit of a thread).
  The join functions now only call the real function for threads that we don't
  manage. Stopping a game from libTAS uses SIGKILL and `timeout` sends SIGTERM to its
  process group, so it showed up only with test scripts. To test a shutdown, send
  SIGTERM to the game alone: with `timeout`, libTAS also kills the game, which hides
  a hang. The handler can still interrupt Mesa in a GL call: one run before this fix
  hung in `delete_textures()`. This is a limit of shutting down from a signal handler.
- `kill -9` while a core is written truncates it. There are no stacks, but the first
  thread of the notes is the faulting one: its registers and signal address are in
  the file, and the `NT_FILE` note maps them to a library. Let the game die by itself
  to get a full core.
- SDL2 dynapi indices (`index_sdl2`) must match the jump table of the real
  library. `SDL2_dynapi_procs.h` has `__LINUX__` entries, and 76e37025 dropped
  the SDL header that defined it: from index 622 on, hooks and `ORIG_SDL2_*`
  calls were one or two slots off (`SDL_RenderGeometryRaw` called
  `SDL_RenderGeometry`, so no OSD, and `SDL_wcsdup` reached the rumble hook).
  Fixed in 7a83edac.
  To check, read each exported wrapper with `objdump -d`: its `jmp
  *slot(%rip)` gives the real slot, and `slot - index*8` must be the same value
  for all functions.
- `SDL_bool` must stay an `int`: SDL2 games read 32 bits, and a hook returning a
  `bool` only sets the lowest 8, so false could be read as true (`SDL_bool` was
  `bool` from 3905f3b8 on, for SDL3 aliases). An SDL3 function cannot be an alias
  of a `SDL_bool` function without a compiler warning, so it wraps it instead.
  Fixed in 62e2f6cd.
- Opening an SDL game controller opens its joystick, like real SDL (upstream's
  solution, which replaced the one of this fork when it was merged in January
  2027). So games now also get `SDL_JOY*` events for it, which may desync movies
  made with a game controller before.
- SDL joystick functions accept a NULL joystick, which a game gets when it opens
  a joystick while no controller is set and ignores the failure. Upstream's
  joystick structs crash there (checked at b23d8c01), so we check for NULL.
- `utils/simplestsdl12game.c` (SDL 1.2), `utils/simplestgame.c` (SDL2) and
  `utils/simplestsdl3game.c` (SDL3) are minimal games: `gcc
  utils/simplestsdl3game.c -o utils/simplestsdl3game $(pkg-config --cflags --libs
  sdl3)`, or `$(sdl-config --cflags --libs)` for SDL 1.2. The arrow keys move
  the square, so a Lua script calling `input.setKey()` from `callback.onInput()`
  checks that inputs reach the game. Lua `print()` doesn't go to stdout.
- With a fresh `XDG_CONFIG_HOME`, add `-s allow_downloads=0` (or `1`): `-n` still
  shows the libraries download dialog when the setting was never answered, and
  nothing happens, without any window from the game or a line in the output.
- Test in a scratch copy of the game: the game writes next to itself (logs,
  saves) and `LaMulana.bin.x86` is a normal copy of 116 MB. Use a private
  `XDG_CONFIG_HOME` with its own `Chaotic-libTAS/libTAS.ini` (data, savestate and movie
  directories in scratch), a rootful Xwayland (`Xwayland :43 -geometry
  1600x1200 -decorate -noreset`) and `env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=xcb
  DISPLAY=:43`. See the same section of `wine.md` for the display tips.
- Run with `-n -s fastforward=false -s logging_file=true -s
  logging_console=false -s logging_level=N`. Level 3 is quiet and keeps the
  game fast, level 4 prints every hooked call that matters, level 5 prints
  each call: restrict it with `logging_include_flags` (`LCF_SDL` is `1<<17`,
  OpenGL `1<<15`, sleep `1<<12`, time get `1<<9`, set `1<<8`, see
  `src/shared/lcf.h`) and `logging_exclude_flags` (`1<<26` is the events
  category: `SDL_PollEvent()` alone made a 240 MB log in 14 s).
- Frames: the window title and the libTAS window show the frame count and fps;
  `xwininfo -root -tree` lists the titles, `ffmpeg -f x11grab -video_size WxH
  -i :43+X,Y -frames:v 1 shot.png` takes a screenshot of a part of the test
  display.
- Threads of a running game: `eu-stack -p <pid>` prints the stack of every
  thread, `/proc/<pid>/task/*/comm` and `wchan` the names and what they wait
  on. Sampling a few times in a row tells a thread that sleeps from one that
  spins. Aggregate the samples by thread and by the first frames.
- A crash: `coredumpctl dump <pid> -o core` (the file is not compressed here),
  then `eu-stack --core core -e <binary>` with `-i` for inlined frames; the
  `libtas32.so` frames resolve only if the library has debug info.
- Game state: with symbols in the binary, `objdump -d -M intel
  --no-show-raw-insn` and `nm -C` locate the globals and the functions; read
  the globals of the live process through `/proc/<pid>/mem`.
- Determinism: pause at a fixed frame from Lua (`runtime.playPause()` in
  `onFrame`), then dump `.data` and `.bss` through `/proc/<pid>/mem` (addresses
  from `readelf -S`) and compare two runs word by word, with `nm -CS` to name the
  symbols. Ignore the words that are pointers in both runs. This names the cause
  directly (`first_seed`, `game_timer`...), and it is much stronger than a
  screenshot. A trace of a few globals can hide a lot: the state and the counter
  of La-Mulana do not change with the inputs at all. Crop the screenshots to the
  game window, and expect differences in the FPS of the OSD and in the pointer.
- Lua state is unreliable across savestates: keep "already saved" flags in files.
- Flush Lua files that are watched from outside. Lua buffers its writes, so a
  trace only moves at multiples of 4096 bytes: two full-render runs looked stuck
  at the same frame (4238), which looked like a deterministic hang.
- With `fastforward_render` at its default, the window keeps the last frame that
  was drawn: a pause at frame 1500 showed frame 1465 (the OSD says so). Use
  `fastforward_render=0` to compare pictures, at about 140 fps here instead of
  about 350, or compare memory.
- shell: zsh does not split an unquoted variable into words, so a list of
  `-s` options in a variable reaches libTAS as one argument
  (`Unknown setting key`). Use a shell function with `"$@"`.
- Keep the throttling of heavy games for 3D games: La-Mulana is light.
- An encode is split into a new file (`name_1.mkv`...) when the window size
  changes, so a game that resizes its window at startup leaves a short first
  file. A run killed by `timeout` leaves the encode unflushed (a few seconds
  readable): quit from Lua with `runtime.quit()` at a fixed frame. Check the
  audio with `ffmpeg -i f.mkv -map 0:a -af volumedetect -f null -` and a
  `showspectrumpic` picture.
- SDL3 has a `disk` audio driver, to get the audio of a native run without
  playing it: `SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=out.raw`.
- `runtime.quit()` from Lua stops the game, but the encode is not finished:
  ffmpeg keeps waiting for input until `timeout` kills it, and the last segment
  is empty or unreadable. The encoder lags 60 to 90 frames behind the game, so
  the frame counter of ffmpeg stops before the quit frame, which looks like a
  stall of the game (several such "stalls" here were only the quit). Read the
  audio of a run killed without a quit instead, whose file is readable up to
  the last written cluster.
- To see which SDL calls a game makes natively (for example a resize that libTAS
  does not trace), run it under `gdb -batch` with breakpoints on the exported
  SDL functions that print their arguments and continue. Without a window
  manager, a game run natively on the test display stays there after `timeout`
  kills gdb: check for leftovers, they slow the next runs.
- The build directory has the program in `bin/` and `libtas.so`, `libtas32.so`
  and the Windows dlls in `lib/`. The program loads the library in
  `../lib/Chaotic-libTAS` (installed layout), or else next to it (AppImages), or
  else in `../lib`. Before, the program was in
  `build/src/program` and the library in `build/src/library`, and a copy of the
  library next to the program did not follow the rebuilds (it hid every fix of
  the library until `--libtas-so-path` was used).
- A build with `-DLIBTAS_I386_LIB_ONLY=ON` in its own directory puts
  `libtas32.so` in its own `lib/`: copy it to `build/lib`, next to
  `libtas.so`, or pass `--libtas32-so-path`.

- `link_function()` stored the result of each lookup directly in the function
  pointer. `dlvsym()` with the x86_64 version `GLIBC_2.3.2` fails on aarch64, so
  it stored null first, and could reset a pointer that another thread had just
  linked and was about to call. Seen once, as a jump to 0 in
  `pthread_cond_wait()` when llvmpipe started its threads after a restart of the
  game. Now only a valid pointer is stored.
- The MCP server (`docs/guides/mcp.md`) can drive a test without Lua or simulated
  keys: start `Chaotic-libTAS --mcp-server --mcp-allow-changes -s allow_downloads=0` on
  the test display, and write JSON-RPC lines to `Chaotic-libTAS --mcp-bridge` from a
  script. `advance` with `read` gives memory values at each frame. Set
  `LIBTAS_MCP_NAME` for both, to not reach the libTAS of the user.

## Open problems

- A memfd (not a savefile) that the game closes after a state was saved is not
  recreated when loading it. One that is only readable, write-sealed or in huge
  pages is not restored, unless it is fully mapped.
- Incremental savestates (`savestate_settings=1`) crash the unit tests when
  loading, even `basic` (seen on aarch64, cause not looked for).
- Reading the mouse outside of X11 windows on Wayland: see the section "Pointer
  position outside of X11 windows" for what is left (several monitors, rotated
  outputs, Weston, WSLg).
- La-Mulana: one non-draw frame around the handover of the main thread moves
  between frames 280 and 283 (about 1 run out of 4; 6 out of 20 in the last
  count). It happens when the system thread hands over to the logic thread,
  which starts to draw while the system thread is still adding its sleeps. The
  length of the delay is the same, so that the state is identical afterwards
  (checked at frames 1500 and 9000 between runs with a different position), but an input
  on these frames (the first frames of the logo, which take no input as far as
  seen) could be read one game frame apart. Requiring 3 idle scans in a row in
  `waitForIdleThreads()` did not change it. It disappears with debug logging.
- The mode only handles the empty polls of `SDL_PollEvent()`. A pump built on
  another function (`SDL_PeepEvents()`, `XPending()`...) is not detected.
- `sleep_handling=3` was only tested with La-Mulana. A thread that really spins
  makes the main thread wait 5 s at each frame (logged as `still busy`).
- Reading an unchecked result of `createBuffer()` was a crash class in the
  audio hooks (fixed for ALSA, SDL and cubeb, see `wine.md`).
- SDL3: no native SDL event reaches an SDL3 game (`pushNativeSDLEvents()` has no
  SDL3 branch and the SDL3 queue is never pumped), so closing the window does
  not send `SDL_EVENT_QUIT`, and resizes done by the window manager are not
  seen. Only the events that libTAS generates are sent.
- SDL3: a game that forks and runs in the child (SRB2 without `-nofork`) runs
  native, without frame control. libTAS could follow the child when the parent
  only waits for it.
- SDL3: `SDL3_dynapi_procs.h` is older than SDL 3.5.0.
- SDL3: other asynchronous window changes (position, fullscreen mode, minimum
  and maximum sizes, which are not hooked) are not synced, so SDL may keep
  stale values for them.
- No OSD is drawn on SDL2 or SDL3 software surfaces.
- SDL3 linked statically (Moon Child FE): the internal sleeps of SDL still add
  to the game time, giving a non-draw frame at startup.
- An encode is not finished when the game is stopped with Lua `runtime.quit()`.
- SDL2: leaving fullscreen does not restore the size of the window.
- The detection of Godot games runs `readelf -WsC`, but the `readelf` of old
  distributions (AlmaLinux 8) has no `-C` option, so it prints its usage and
  Godot is not detected.
