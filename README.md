## <img src="libTAS.svg" width="24"/> Chaotic libTAS

[![Discord](https://img.shields.io/discord/1564477467069124620?logo=discord)](https://discord.gg/amFSM2z3fa)
[![Website](https://img.shields.io/badge/website-blue)](https://clementgallet.github.io/libTAS/)


GNU/Linux software to give TAS tools to games. Code originates from [SuperMeatBoyTaser](https://github.com/DeathlyDeep/SuperMeatBoyTaser). It requires a GNU/Linux system with a recent kernel (at least 3.17 for the `memfd_create` syscall). Supported archs are `x86_64`, `x86` and `aarch64`. You will need Mesa's llvmpipe OpenGL driver to support savestates for games using OpenGL.

Chaotic libTAS is a fork of [libTAS](https://github.com/clementgallet/libTAS) which aims to add modernizations, fix longstanding bugs, and revive support for Windows games through Wine/Proton, among other things. It can be installed alongside the original: the command is `Chaotic-libTAS`, and it has its own packages and settings. The first time it runs, it offers to copy the settings and data of the original libTAS, if any. See [TODO.md](TODO.md) and how to [run Windows games through Wine/Proton](#run-windows-games-through-wineproton).

Discord server, for Chaotic libTAS: https://discord.gg/amFSM2z3fa

Discord server, for the original libTAS: https://discord.gg/3MBVAzU

Website, for the original libTAS: https://clementgallet.github.io/libTAS/ (still in progress)

Additional documentation on tasvideos.org: https://tasvideos.org/EmulatorResources/LibTAS

## Supported Games

Initial work was done to support games using the SDL library (which is the case of many indie games), but other engines are supported now.

By default, you should look for a drm-free version of the game. Games installed through Steam may or may not work. Some Steam games are in fact drm-free, they work without Steam running, or they just need some simple operations. For the other games, there is a "Virtual Steam client" setting in libTAS which implements a dummy Steam client, but it doesn't support every game. Of course, all of this only applies to games that don't have any active protection measure. For more details, check the [Game Compatibility](https://tasvideos.org/EmulatorResources/LibTAS/GameCompatibility) page.

There is also initial support for Windows games through wine. Details are given below.

## Non-Linux users

If you don't have a Linux system beforehand, there are several options that you can choose:
- Run libTAS using [WSL 2](https://clementgallet.github.io/libTAS/guides/wsl/) (Windows Subsystem for Linux) (preferred option)
- Install Linux on a virtual machine. Grab a virtualization software (e.g. VirtualBox) and a Linux distribution (e.g. Ubuntu). If you have a 64-bit computer, install a 64-bit Linux distribution, which will allow you to run both 32-bit and 64-bit games. Note for Ubuntu users that you need a recent version (17.10 minimum).

## Install

Chaotic libTAS has no stable release yet: use the last [nightly release](https://github.com/P-AS/Chaotic-libTAS/releases) (deb packages and AppImages, x86_64 and aarch64). One is published every day when there are changes. It has the version it is based on and its date in its name, such as `1.4.8-nightly-2026-12-29`, and is never deleted, so note which one you make a movie with. There are also [builds of each commit](https://github.com/P-AS/Chaotic-libTAS/actions/workflows/build.yml). Stable versions of the original libTAS are in its [Releases](https://github.com/clementgallet/libTAS/releases) page. The current dependencies are:

* `libc6`, `libgcc1`, `libstdc++6`
* `libqt6core6`, `libqt6gui6`, `libqt6svg6`, `libqt6widgets6`, `qt6-qpa-plugins`
* `libx11-6`, `libxcb1`, `libxcb-keysyms1`, `libxcb-xkb1`
* `liblua5.4-0`
* `ffmpeg`
* `libcap`
* `file`
* `libswresample2` or `libswresample3` or `libswresample4` or `libswresample5` or `libswresample6`, `libasound2`
* `libswscale5` or `libswscale6` or `libswscale7` or `libswscale8` or `libswscale9`

Installing with the debian package will install all the required packages as well.

On older distributions, use the AppImage with `anylinux` in its name, which bundles all its libraries and only needs glibc 2.28 for the games, or the x86_64 files with `ubuntu22.04` in their name.

## Building

A PKGBUILD is available for Arch Linux on the [AUR](https://aur.archlinux.org/packages/libtas/).

### Dependencies

You will need to download and install the following to build libTAS:

* Deb: `apt-get install build-essential cmake pkg-config libx11-dev libx11-xcb-dev qt6-base-dev qt6-svg-dev libxcb1-dev libxcb-keysyms1-dev libxcb-xkb-dev libxcb-randr0-dev libxkbcommon-dev libxi-dev libgl-dev libegl-dev libudev-dev liblua5.4-dev libasound2-dev libavutil-dev libswresample-dev libswscale-dev ffmpeg libcap-dev`
  (optional, to read the mouse outside of windows on Wayland: `libwayland-dev wayland-protocols libglib2.0-dev libpipewire-0.3-dev`)
* Arch: `pacman -S base-devel cmake pkgconf qt6-base qt6-svg xcb-util-cursor alsa-lib lua ffmpeg libcap`
  (optional, to read the mouse outside of windows on Wayland: `wayland wayland-protocols glib2 pipewire`)

### Cloning

    git clone https://github.com/P-AS/Chaotic-libTAS.git
    cd Chaotic-libTAS

### Building

    ./build.sh

This configures the project with CMake into the `build` directory, and builds it. Use `./build.sh --appimage` to also build an AppImage. Any extra argument is passed to CMake, and you can also use CMake directly:

    cmake -S . -B build
    cmake --build build

The build directory then has the program in `bin/Chaotic-libTAS`, and the `libtas.so` library (with `libtas32.so` and the dlls for Windows games, when built) in `lib/`. libTAS can be run from there directly: `build/bin/libTAS`.

The following CMake options are available (the former `configure` flags are still accepted by `build.sh`):

* `-DLIBTAS_BUILD_I386=ON` (`--with-i386`): also build the 32-bit `libtas32.so` library (see Dual-arch)
* `-DLIBTAS_I386_LIB_ONLY=ON` (`--enable-i386-lib`): only build the 32-bit library
* `-DLIBTAS_LIB_ONLY=ON`: only build the libraries loaded in games, not the program (can be combined with `-DLIBTAS_BUILD_I386=ON`)
* `-DLIBTAS_RELEASE_BUILD=ON` (`--enable-release-build`): do not embed the git commit
* `-DLIBTAS_BUILD_DATE=OFF` (`--disable-build-date`): do not embed the git commit date
* `-DLIBTAS_QT_VERSION=5`: build the GUI with Qt5 (at least 5.6) instead of Qt6

Be careful that you must compile your code in the same arch as the game. If you have an amd64 system and you only have access to a i386 game, you can cross-compile the code to i386 (see below).

### Install

    cd build
    sudo make install

### Dual-arch

If you have an amd64 system and you want to run both i386 or amd64 games, you can install libTAS 32-bit library together with the amd64 build. To do that, you can build using `./build.sh --with-i386`, which will produce an additional `libtas32.so` (32-bit) library together with amd64 builds of `libTAS` GUI and `libtas.so` library.

You will need the 32-bit version of libraries `libX11`, `libX11-xcb`, `libasound`, `libavutil`, `libswresample`, the 32-bit version of the headers for `libavutil`, `libswresample` and `libswscale`. You will also need your compiler to be able to cross-compile, by installing `g++-multilib` if using g++ compiler. When running a game, libTAS will choose automatically the right `libtas.so` library based on the game arch.

* Deb: `apt-get install libx11-6:i386 libx11-xcb1:i386 libasound2:i386 libavutil56:i386 libavutil-dev:i386 libswresample-dev:i386 libswresample3:i386 libswscale-dev:i386 libswscale8:i386`

## Run

To run this program, you can use the program shortcut in your system menu, or open a terminal and enter:

    libTAS [game_executable_path [game_cmdline_arguments]]

You can type `Chaotic-libTAS -h` to have a description of the program options.

The program prompts a graphical user interface where you can start the game or change several options. Details of the different options are available [here](https://tasvideos.org/EmulatorResources/LibTAS/MenuOptions)

There are a few things to take care before being able to run a game. You might want to look at the software [usage](https://tasvideos.org/EmulatorResources/LibTAS/Usage).

Here are the default controls when the game has started:

- frame advancing, using the `V` key
- pause/play, using the `pause` key
- fast forward, using the `tab` key

Note: the game starts up **paused**.

## Use with an AI agent

libTAS has an MCP server, in `Tools > MCP Server...`, that lets an AI agent look at the game and the movie, and change them if you allow it. See [the guide](docs/guides/mcp.md).

## Programmatic control (optional)

On Linux, set `LIBTAS_CONTROL_SOCKET` to an absolute path in a private directory
to enable the local JSON control API. See [the remote control protocol](docs/remote-control.md)
for savestates, frame stepping, input overrides and a Python client example.

## Run Windows games through Wine/Proton

> [!IMPORTANT]
> Wine/Proton support is experimental. Not all games will work yet. If possible, you should use a native Linux version of your game.

To launch Windows games through Wine, you first need to install Wine on your system (it must be located somewhere in $PATH).

Some Windows Steam games need Proton in order to run. To do this, install Proton through Steam, and under File --> Executable Options, enable Proton and add its path.

In the game executable field, you must set the Windows `.exe` executable (both 32-bit and 64-bit are supported, with 32-bit games using Wine's WoW64 mode). It will detect a Windows executable and launch Wine with the right options.

Games using Direct3D currently run under WineD3D. Support for other translation layers, such as DXVK and VKD3D, have not been added yet.

libTAS blocks the pulseaudio driver of Wine (`winepulse.so`), so that Wine outputs audio through alsa, which libTAS handles.

For more information, [`wine.md`](wine.md) documents how Windows games run under libTAS: how it is hooked, what was tested, the design choices, and the known limitations in its [Open problems](wine.md#open-problems) section. Read it before reporting a Wine issue.

## Run on Linux using Docker

The [Dockerfile](Dockerfile) builds a Debian 13 image with Chaotic libTAS, [Ruffle](https://ruffle.rs) (Flash player) and [PCem](https://github.com/TASEmulators/pcem) (PC emulator). On x86_64, it can also run 32-bit games.

### Install

- install docker through your usual package manager
- you may want to use docker as a non-root user. To do that, create the docker group: `sudo groupadd docker` and add the user to the group: `sudo usermod -aG docker $USER`
- from the directory of this repository, run `docker build -t chaotic-libtas .`. It downloads and builds the last version of each program, so it takes a while. To choose the versions (tags, branches or commits), add for example `--build-arg LIBTAS_VERSION=next`. `RUFFLE_VERSION` and `PCEM_VERSION` are also available.

### Run

- to launch the container, run:

```
docker run --net=host -ti --rm -v /tmp/.X11-unix:/tmp/.X11-unix -v "$XAUTHORITY:/root/.Xauthority:rw" -e DISPLAY chaotic-libtas
```

This should open a terminal in your container. You can then enter `Chaotic-libTAS` to launch the program. If everything goes right, you should see the libtas window appear. If you want to access to your local files, you can add `-v $HOME:/home` in the command options to map your $HOME directory to `/home`. Because of how Docker works, everything that is modified outside of this directory will not be preserved on later instances of the container.

## Logo

Made by brunovalads.

## License

Chaotic libTAS is distributed under the terms of the GNU General Public License v3.

    Copyright (C) 2016-2024 clementgallet
    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>

Dear ImGui is licensed under the MIT License

QHexView is licensed under the MIT License
