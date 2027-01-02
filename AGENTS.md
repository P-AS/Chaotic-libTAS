# Notes for agents

## Changelog

Every change you make must be recorded in `CHANGELOG.md`, in the same commit
as the change itself. Do not wait to be asked.

* Add entries under the `## [Unreleased]` section at the top of the file.
* Pick the matching subsection: `### Added` (new features, hooks, options),
  `### Changed` (behavior changes to existing features) or `### Fixed`
  (bug fixes). Create the subsection if it is missing, keeping the order
  Added, Changed, Fixed.
* Append the entry at the end of the subsection's list: newest entries go at
  the bottom, so never insert one above existing entries.
* Follow the existing style:
  * One bullet per change, starting with `* ` and a capitalized verb or
    subject (e.g. `* Add hooks for Unity 2023`, `* Fix SDL_RenderSetLogicalSize being called with 0s`).
  * Keep it short, a single line where possible, with no trailing period.
  * Wrap long entries at around 80 columns, indenting continuation lines by
    two spaces.
  * Prefix with the subsystem when helpful (e.g. `* Vulkan: ...`,
    `* aarch64: ...`, `* Steam: ...`, `* Input editor: ...`).
  * Reference GitHub issues/PRs in parentheses when relevant, e.g. `(#741)`
    or `(fix #745)`.
* Describe the user-visible effect, not implementation details.
* Never rewrite existing entries, including the ones under `## [Unreleased]`.
  When a later change alters, renames or reverts something, add a new entry
  that says so, and leave the old one as it is.

## Merging upstream

1. This is a soft fork of [libTAS](https://github.com/clementgallet/libTAS)
   (upstream).
2. Commits and solutions (for a problem) from upstream take precedence over
   commits and solutions from this fork.

When both fixed the same problem, keep upstream's solution and remove ours. What
ours covers and upstream's does not, such as a fallback for older systems, is
kept on top of it.

## Command-line options

When testing or automating libTAS, prefer the command-line options (such as
`-s KEY=VALUE`, `-n`, `-l`) over editing ini files or driving the UI. If the
existing options are not sufficient for what you need, expand them (add the
missing keys to `Config::applyCliSetting()` or add a new option) instead of
working around them, and record it in `CHANGELOG.md`.

## Running programs with windows

Run everything that can open a window (libTAS, games, unit tests) inside one
persistent rootful Xwayland window, never directly on the user's display.

- The window does not close: not at the end of a task, a turn or a session.
  Only close it when the user asks.
- A background task of the agent is not enough, as it stops with the session.
  Start it as a user service, if `systemctl --user is-active claude-xwayland`
  says that it is not running:

  ```
  systemd-run --user --unit=claude-xwayland \
      --setenv=WAYLAND_DISPLAY=$WAYLAND_DISPLAY -p Restart=on-failure \
      /usr/bin/Xwayland :7 -decorate -noreset -geometry 1280x720
  ```

- If display `:7` is taken, use another free number.
- Run programs with `DISPLAY` set to it, `WAYLAND_DISPLAY` unset and
  `QT_QPA_PLATFORM=xcb`, otherwise they open on the Wayland session.
- Nothing must wait on a dialog in that window: use `-n`, with fresh config
  folders so that the settings of the user are not touched.

## Wine

`wine.md` documents everything about running Windows games through Wine:
problems found, how they were fixed, design choices, and what is still open.

- Read it before working on anything Wine related.
- When you fix a Wine problem, make a design choice, find a limitation, or learn
  something worth knowing (including debugging techniques), add it to
  `wine.md` in the matching section, with the commit hash when there is one.
- Keep the "Open problems" section current: add what you could not solve and
  remove what you fixed.

## Native Linux games

`libtas.md` documents everything about running native Linux games: how the
games are built, what makes them fail under libTAS, how they were fixed, design
choices, debugging techniques, and what is still open.

- Read it before working on anything native-game related (a Linux binary, not
  a Windows game through Wine: those are in `wine.md`).
- When you fix a problem of a native game, make a design choice, find a
  limitation, or learn something worth knowing (including debugging
  techniques), add it to `libtas.md` in the matching section, with the commit
  hash when there is one.
- Keep the "Open problems" section current: add what you could not solve and
  remove what you fixed.

## Commits and pull requests

- Separate commits are always preferred: one per topic, each with its own
  changelog entry.
- Never credit an AI model or tool in a commit or pull request: no
  `Co-Authored-By:` (or similar) trailer for it, and no "Generated with"
  line.
- Title: brief, `topic: what changed`, for example `vulkan: wait for each image to be presented`.
- Description: only when the title does not say enough. Bullet points with `-`, and sub bullet points where
  they help:

  ```
  savefiles: log when a file cannot be truncated

  - Failures of ftruncate() and getcwd() are no longer ignored
    - Without a current directory, a relative path is not a savefile
  - Tested: build on Ubuntu 22.04, without compiler warnings
  ```
