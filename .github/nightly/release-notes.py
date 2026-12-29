#!/usr/bin/env python3
"""Write the notes of a nightly release: the entries added to CHANGELOG.md
since the previous nightly, and which file to download.

Usage: release-notes.py REPOSITORY COMMIT BUILD_ID [PREVIOUS_TAG]
"""

import subprocess
import sys


def changelog(commit):
    """List the (section, entry) of the changelog at this commit"""
    text = subprocess.run(["git", "show", f"{commit}:CHANGELOG.md"],
                          check=True, capture_output=True, text=True).stdout
    entries = []
    section = None
    for line in text.splitlines():
        if line.startswith("#"):
            section = line.lstrip("# ") if line.startswith("### ") else None
            entry = None
        elif line.startswith("* ") and section:
            entry = [line]
            entries.append((section, entry))
        elif line.startswith("  ") and line.strip() and entry:
            entry.append(line)
        else:
            entry = None
    return [(section, "\n".join(entry)) for section, entry in entries]


def main():
    repository, commit, build_id = sys.argv[1:4]
    previous = sys.argv[4] if len(sys.argv) > 4 else ""
    url = f"https://github.com/{repository}"

    print(f"Built from {url}/commit/{commit}\n")

    if previous:
        old = set(changelog(previous))
        new = [entry for entry in changelog(commit) if entry not in old]
        for section in dict.fromkeys(section for section, _ in new):
            print(f"### {section}\n")
            print("\n".join(text for s, text in new if s == section) + "\n")
        print(f"[All the commits since {previous}]({url}/compare/{previous}...{commit})\n")
    else:
        print(f"See the [changelog]({url}/blob/{commit}/CHANGELOG.md) for what changed.\n")

    print(f"""### Which file to download

| System | File |
| --- | --- |
| Any distribution | `Chaotic-libTAS-anylinux-appimage-x86_64-{build_id}.AppImage` |
| Debian, Ubuntu | `Chaotic-libTAS-deb-x86_64-{build_id}.deb` |
| 32-bit games, with the deb package | `Chaotic-libTAS32-deb-x86_64-{build_id}.deb` |
| Ubuntu 22.04 | the ones with `ubuntu22.04` in their name |

The files with `aarch64` are for ARM processors.""")


if __name__ == "__main__":
    main()
