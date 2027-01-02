/*
    Copyright 2015-2026 Clément Gallet <clement.gallet@ens-lyon.org>

    This file is part of libTAS.

    libTAS is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    libTAS is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with libTAS.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "GameThread.h"
#include "AutoDetect.h"
#include "utils.h"
#include "Context.h"
#include "LogOutput.h"
#include "../shared/SharedConfig.h"
#include "../shared/lcf.h"
#include "../library/wine/xinputshared.h"

#include <algorithm> // std::replace
#include <string>
#include <sstream>
#include <iostream>
#include <unistd.h> // chdir()
#include <fcntl.h> // O_RDWR, O_CREAT
#include <filesystem>
#include <cstring> // memset
#include <sys/stat.h> // S_IRUSR

std::string GameThread::xinputSharedFile(pid_t program_pid)
{
    return "/dev/shm/libtas-xinput-" + std::to_string(program_pid);
}

/* Create the file that gives the controllers of libtas to the xinput dlls of
 * Windows games (see xinputshared.h), with neutral controllers, and give its
 * path to the game. Does nothing if our dlls are not installed. */
static void setXInputSharedFile(Context *context)
{
    std::filesystem::path dll = context->libtaspath.parent_path() / "libtas-xinput1_3.dll";
    if (!std::filesystem::exists(dll))
        return;

    std::string path = GameThread::xinputSharedFile(getppid());
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        std::cerr << "Could not create " << path << ", controllers will not work in this Windows game" << std::endl;
        return;
    }

    XInputShm shm;
    memset(&shm, 0, sizeof(shm));
    shm.magic = LIBTAS_XINPUT_SHM_MAGIC;
    shm.version = LIBTAS_XINPUT_SHM_VERSION;
    shm.pad_count = std::min<int>(context->config.sc.nb_controllers, LIBTAS_XINPUT_MAX_PADS);
    for (uint32_t i = 0; i < shm.pad_count; i++) {
        shm.pads[i].connected = 1;
        shm.pads[i].packet = 1;
    }
    bool ok = (write(fd, &shm, sizeof(shm)) == static_cast<ssize_t>(sizeof(shm)));
    close(fd);

    if (ok)
        setenv(LIBTAS_XINPUT_SHM_ENV, path.c_str(), 1);
}

void GameThread::set_env_variables(Context *context, int gameArch)
{
    /* Not interested in macos flag */
    gameArch &= BT_TYPEMASK;

#ifdef __unix__
    /* Update the LD_LIBRARY_PATH environment variable */
    std::ostringstream oss_lib;
    if (gameArch == BT_ELF32)
        oss_lib << context->config.extralib32dir.c_str();
    else if (gameArch == BT_ELF64)
        oss_lib << context->config.extralib64dir.c_str();
    
    if (!context->config.libdir.empty())
        oss_lib << ":" << context->config.libdir;

    char* oldlibpath = getenv("LD_LIBRARY_PATH");
    if (oldlibpath)
        oss_lib << ":" << oldlibpath;
    
    setenv("LD_LIBRARY_PATH", oss_lib.str().c_str(), 1);
#endif

    /* Change the working directory to the user-defined one or game directory */
    std::filesystem::path newdir = context->config.rundir;
    if (newdir.empty())
        newdir = context->gameexecutable.parent_path();

    std::filesystem::current_path(newdir);
    
    /* Set PWD environment variable because games may use it and chdir
     * does not update it.
     */
    setenv("PWD", newdir.c_str(), 1);

    /* Turn off vsync so that we can get a more stable framerate */
    setenv("vblank_mode", "0", 1);

    /* Set additional environment variables regarding Mesa and VDPAU configurations */
    if (context->config.sc.opengl_soft) {
        setenv("__GLX_VENDOR_LIBRARY_NAME", "mesa", 1);
        setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1);

        /* Select the lavapipe Vulkan driver by name, wherever it is installed */
        setenv("VK_LOADER_DRIVERS_SELECT", "lvp_icd*", 1);

        /* Loaders older than 1.3.234 ignore it, so also give them the driver
         * files found at the standard locations, whatever the arch suffix. The
         * oldest ones only read VK_ICD_FILENAMES, which newer ones ignore when
         * VK_DRIVER_FILES is set */
        std::string lvp_files;
        for (const char* dir : {"/usr/share/vulkan/icd.d", "/usr/local/share/vulkan/icd.d", "/etc/vulkan/icd.d"}) {
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
                std::string filename = entry.path().filename().string();
                if ((filename.rfind("lvp_icd", 0) == 0) && (entry.path().extension() == ".json")) {
                    if (!lvp_files.empty())
                        lvp_files += ":";
                    lvp_files += entry.path().string();
                }
            }
        }
        if (!lvp_files.empty()) {
            setenv("VK_DRIVER_FILES", lvp_files.c_str(), 1);
            setenv("VK_ICD_FILENAMES", lvp_files.c_str(), 1);
        }

        setenv("VDPAU_DRIVER", "va_gl", 1);
        setenv("VDPAU_QUIRKS", "AvoidVA", 1);
    }

    /* If we prefer OpenAL Soft, we'll want to force it to use either SDL2 or ALSA internally */
    if (context->config.sc.openal_soft) {
        setenv("ALSOFT_DRIVERS", "sdl2,alsa", 1);
    }

    /* Disable Wayland support */
    setenv("WAYLAND_DISPLAY", "", 1);

    /* Pass libtas library path to the game */
    setenv("LIBTAS_LIBRARY_PATH", context->libtaspath.c_str(), 1);

    setenv("LIBTAS_START_FRAME", std::to_string(context->framecount).c_str(), 1);

    /* Override timezone for determinism */
    setenv("TZ", "UTC0", 1);

    /* Prevent glibc from initializing rseq for each thread. This is required starting from
     * Linux 7.0.10, where rseq v2 checks that user-space variables were not modified,
     * and raise a segfault if so. However, savestate code modifies the rseq variables,
     * which causes a segfault when the game is resumed.
     * This workaround may break in the future...
     * Relevant kernel commit: <https://github.com/torvalds/linux/commit/82f572449cfe75f12ea985986da60e11f308f77d> */
    setenv("GLIBC_TUNABLES", "glibc.pthread.rseq=0", 1);

    /* Set wine-specific env variables */
    if (isWindowsBinary(gameArch)) {

        /* Set specific env variables for Proton */
        std::filesystem::path distpath;
        if (context->config.use_proton && !context->config.proton_path.empty())
            distpath = protonDistPath(context->config.proton_path);

        auto isEnvSet = [context](const char* name) {
            if (getenv(name))
                return true;
            for (const auto& env_var : context->config.env_overrides)
                if (env_var.first == name)
                    return true;
            return false;
        };

        /* Give the app id of the game to its Steam API (the virtual Steam
         * client, or the real one), from its Steam library, whether the game
         * runs through Proton or plain Wine. */
        std::filesystem::path steamapps;
        std::string appid = steamAppId(context->gamepath, &steamapps);
        if (!appid.empty()) {
            for (const char* name : {"SteamAppId", "SteamGameId", "STEAM_COMPAT_APP_ID"})
                if (!isEnvSet(name))
                    setenv(name, appid.c_str(), 1);
        }

        if (!protonScriptPath(context).empty()) {
            /* The proton script sets up the prefix and the environment of
             * wine, and starts the game from its steam.exe, which connects
             * to the running Steam client (needed by games wrapped with the
             * Steam DRM). Give it what Steam would, unless the user did. */
            /* Use the prefix of the game in its Steam library, like Steam */
            if (!isEnvSet("STEAM_COMPAT_DATA_PATH")) {
                std::filesystem::path compatdata;
                if (!steamapps.empty() && !appid.empty())
                    compatdata = steamapps / "compatdata" / appid;
                else
                    compatdata = context->config.datadir / "proton" / context->gamename;
                std::error_code ec;
                std::filesystem::create_directories(compatdata, ec);
                setenv("STEAM_COMPAT_DATA_PATH", compatdata.c_str(), 1);
            }

            if (!isEnvSet("STEAM_COMPAT_CLIENT_INSTALL_PATH")) {
                const char* home = getenv("HOME");
                if (home) {
                    for (const char* dir : {"/.local/share/Steam", "/.steam/steam"}) {
                        std::filesystem::path steamdir = std::string(home) + dir;
                        if (std::filesystem::exists(steamdir)) {
                            setenv("STEAM_COMPAT_CLIENT_INSTALL_PATH", steamdir.c_str(), 1);
                            break;
                        }
                    }
                }
            }

            /* Run 32-bit games in a 64-bit process, like the wine that we
             * detected in findWinePath(). Proton 10 has a separate WoW64
             * build of wine in `bin-wow64`, while the single wine of Proton
             * 11 runs 32-bit games in a 32-bit process unless asked. Older
             * Proton versions ignore this variable. */
            if (!isEnvSet("PROTON_USE_WOW64"))
                setenv("PROTON_USE_WOW64", "1", 1);

            /* Proton draws Direct3D 8 to 11 games with Vulkan (DXVK and
             * vkd3d-proton), while our Wine support draws through wined3d
             * and OpenGL (see the CSMT setting below), and Vulkan has no
             * software driver when lavapipe is not installed */
            if (!isEnvSet("PROTON_USE_WINED3D"))
                setenv("PROTON_USE_WINED3D", "1", 1);

            /* Proton keeps the real display mode and scales fullscreen games
             * to the size of the screen. With a custom screen resolution, let
             * Wine switch the display mode instead, which we fake, so that
             * the game window has that resolution. */
            if (context->config.sc.screen_width && !isEnvSet("WINE_DISABLE_FULLSCREEN_HACK"))
                setenv("WINE_DISABLE_FULLSCREEN_HACK", "1", 1);
        }
        else if (!distpath.empty()) {
            std::string winedllpath = (distpath / "lib64" / "wine").string();
            winedllpath += ":";
            winedllpath += (distpath / "lib" / "wine").string();
            setenv("WINEDLLPATH", winedllpath.c_str(), 1);

            char* oldlibpath = getenv("LD_LIBRARY_PATH");
            std::string libpath = (distpath / "lib64").string();
            libpath += ":";
            libpath += (distpath / "lib").string();
            if (oldlibpath) {
                libpath += ":";
                libpath += oldlibpath;
            }
            setenv("LD_LIBRARY_PATH", libpath.c_str(), 1);

            std::filesystem::path wineprefix = distpath / "share" / "default_pfx";
            setenv("WINEPREFIX", wineprefix.c_str(), 1);
        }

        /* Wine takes the display modes and the monitor size from its
         * explorer.exe process, where libtas is not initialized, so give it
         * the custom screen resolution there */
        if (context->config.sc.screen_width) {
            std::string screen_size = std::to_string(context->config.sc.screen_width) + "x" + std::to_string(context->config.sc.screen_height);
            setenv("LIBTAS_WINE_SCREEN_SIZE", screen_size.c_str(), 1);
        }
        else {
            unsetenv("LIBTAS_WINE_SCREEN_SIZE");
        }

        /* We need to delay libtas hooking for wine process, whose first
         * image execs another one. The game started by the steam.exe of
         * Proton has a single image. */
        bool proton_script = !protonScriptPath(context).empty();
        if (!proton_script)
            setenv("LIBTAS_DELAY_INIT", "1", 1);

        /* Wine starts other processes (wineserver, wineboot, explorer...)
         * that must not be hooked, so tell libtas which one is the game */
        setenv("LIBTAS_WINE_GAME", context->gameexecutable.filename().c_str(), 1);

        /* wined3d presents frames from its command stream thread, while
         * the game thread keeps running and sleeping, which triggers
         * non-draw frames. Disable it so that frames are presented by the
         * game thread. */
        std::string d3dconfig;
        char* oldd3dconfig = getenv("WINE_D3D_CONFIG");
        if (oldd3dconfig)
            d3dconfig = oldd3dconfig;
        if (d3dconfig.find("csmt") == std::string::npos) {
            if (!d3dconfig.empty())
                d3dconfig += ",";
            d3dconfig += "csmt=0x0";
            setenv("WINE_D3D_CONFIG", d3dconfig.c_str(), 1);
        }

        /* Since Wine 10.2, WoW64 wine starts 32-bit games from a 64-bit process
         * running start.exe, which creates a new process for the game, unless
         * WINEARCH is wow64. Tell libtas to only hook this new process. Older
         * versions keep the game in the first process. */
        std::filesystem::path winepath = findWinePath(context, gameArch);
        if (!proton_script && ((gameArch & BT_TYPEMASK) != BT_PE32P) &&
            (wineProcessArch(winepath, gameArch) == BT_ELF64) &&
            wineSupportsWow64Arch(winepath)) {
            const char* winearch = getenv("WINEARCH");
            for (const auto& env_var : context->config.env_overrides)
                if (env_var.first == "WINEARCH")
                    winearch = env_var.second.c_str();
            if (!winearch || (strcmp(winearch, "wow64") != 0))
                setenv("LIBTAS_WINE_RESTART", "1", 1);
        }

        /* Windows games get the controllers of libtas through our xinput dlls */
        setXInputSharedFile(context);

        /* The virtual Steam client of Windows games is a dll that libtas
         * loads instead of the steam_api.dll of the game, and which cannot
         * receive messages from us, so give it its folders here */
        if (context->config.sc.virtual_steam) {
            std::filesystem::path remotestorage = context->config.steamuserdir;
            remotestorage /= context->gamename;
            setenv("LIBTAS_STEAM_USER_DATA_PATH", context->config.steamuserdir.c_str(), 1);
            setenv("LIBTAS_STEAM_CLOUD", context->config.sc.steam_cloud ? "1" : "0", 1);
            setenv("LIBTAS_STEAM_REMOTE_STORAGE", remotestorage.c_str(), 1);

            /* Its logs follow the log level of the game, and go to a file
             * as Windows GUI programs have no stderr. The unix path tells
             * libtas not to keep that file in memory as a savefile. */
            const SharedConfig& sc = context->config.sc;
            unsigned int steam_level = LL_WARN;
            if ((sc.logging_include_flags & LCF_STEAM) && !(sc.logging_exclude_flags & LCF_STEAM))
                steam_level = sc.logging_level;
            setenv("LIBTAS_STEAM_LOG_LEVEL", std::to_string(steam_level).c_str(), 1);

            std::filesystem::path steamlog = context->config.datadir / "steam_api.log";
            std::string winpath = "Z:" + steamlog.string();
            std::replace(winpath.begin(), winpath.end(), '/', '\\');
            setenv("LIBTAS_STEAM_LOG_FILE", winpath.c_str(), 1);
            setenv("LIBTAS_STEAM_LOG_UNIX_FILE", steamlog.c_str(), 1);
        }
    }
    else {
        /* Tell SDL >= 2.0.2 to let us override functions even if it is statically linked.
         * Does not work for wine games, because our custom SDL functions don't
         * have the correct calling convention. */
        setenv("SDL_DYNAMIC_API", context->libtaspath.c_str(), 1);
        setenv("SDL3_DYNAMIC_API", context->libtaspath.c_str(), 1);

        /* sdl12-compat otherwise draws OpenGL games into its own framebuffer,
         * which it copies to the window over our OSD. */
        setenv("SDL12COMPAT_OPENGL_SCALING", "0", 1);
    }

    /* Apply user-defined environment variables last so they override previous values. */
    for (const auto& env_var : context->config.env_overrides) {
        if (!env_var.first.empty())
            setenv(env_var.first.c_str(), env_var.second.c_str(), 1);
    }
}

std::list<std::string> GameThread::build_arg_list(Context *context, int gameArch)
{
    bool macappflag = gameArch & BT_MACOSAPP;
    gameArch &= BT_TYPEMASK;

    /* Build the argument list to be fed to execv */
    std::list<std::string> arg_list;

    std::filesystem::path protonscript = protonScriptPath(context);
    if (isWindowsBinary(gameArch) && !protonscript.empty()) {
        /* Let the proton script start the game */
        arg_list.push_back(protonscript.string());
        arg_list.push_back("run");
        arg_list.push_back(context->gameexecutable);
    }
    else if (isWindowsBinary(gameArch)) {
        /* Change the executable to wine. Its presence was already checked
         * in ui/ErrorChecking.cpp */
        arg_list.push_back(findWinePath(context, gameArch).string());

        /* Push the game executable as the first command-line argument */
        /* Wine can fail if not specifying a Windows path */
        context->gameexecutable = "Z:" / context->gameexecutable;
        arg_list.push_back(context->gameexecutable);
    }
    else {
        if (context->attach_gdb) {
            std::string cmd;

            switch (context->config.debugger) {
            case Config::DEBUGGER_GDB:
                cmd = "which gdb";
                break;
            case Config::DEBUGGER_LLDB:
                cmd = "which lldb";
                break;
            case Config::DEBUGGER_STRACE:
                cmd = "which strace";
                break;
            }

            std::string dbgpath = queryCmd(cmd);
            arg_list.push_back(dbgpath);

            std::string ldpreloadstr = context->libtaspath;
            if (!context->old_ld_preload.empty()) {
                ldpreloadstr += ":";
                ldpreloadstr += context->old_ld_preload;
            }

            /* Push debugger arguments */
            switch (context->config.debugger) {
            case Config::DEBUGGER_GDB: {
                arg_list.push_back("-q");
                arg_list.push_back("-ex");

                /* LD_PRELOAD must be set inside a gdb
                 * command to be effective */
                ldpreloadstr.insert(0, "set exec-wrapper env 'LD_PRELOAD=");
                ldpreloadstr += "'";
                arg_list.push_back(ldpreloadstr);

                /* We are using SIGSYS and SIGXFSZ for savestates, so don't
                 * print and pause when one signal is sent *
                 * Signals SIGPWR SIGXCPU SIG35 and SIG36 are used a lot in some games */
                arg_list.push_back("-ex");
                arg_list.push_back("handle SIGSYS SIGXFSZ SIGUSR1 SIGUSR2 SIGPWR SIGXCPU SIG34 SIG35 SIG36 nostop noprint");
                arg_list.push_back("-ex");
                arg_list.push_back("run");
                arg_list.push_back("--args");

                break;
            }
            case Config::DEBUGGER_LLDB: {
                arg_list.push_back("-o");

                /* LD_PRELOAD/DYLD_INSERT_LIBRARIES must be set inside an lldb
                 * command to be effective */
#ifdef __unix__
                ldpreloadstr.insert(0, "set se target.env-vars 'LD_PRELOAD=");
#elif defined(__APPLE__) && defined(__MACH__)
                ldpreloadstr.insert(0, "set se target.env-vars 'DYLD_INSERT_LIBRARIES=");
#endif
                ldpreloadstr += "'";
                arg_list.push_back(ldpreloadstr);

#if defined(__APPLE__) && defined(__MACH__)
                arg_list.push_back("-o");
                arg_list.push_back("set se target.env-vars 'DYLD_FORCE_FLAT_NAMESPACE=1'");
#endif

                /* We are using SIGSYS and SIGXFSZ for savestates, so don't
                 * print and pause when one signal is sent */
                arg_list.push_back("-o");
                arg_list.push_back("run");
                /* Signal handling cannot be performed in llvm before the process has started */
//                arg_list.push_back("-o");
//                arg_list.push_back("process handle -n false -p false -s false SIGSYS SIGXFSZ SIGUSR1 SIGUSR2 SIGXCPU");
                arg_list.push_back("--");

                break;
            }
            case Config::DEBUGGER_STRACE: {
                arg_list.push_back("-f"); // trace all threads

                /* LD_PRELOAD must be set inside as strace argument */
                arg_list.push_back("-E");
                ldpreloadstr.insert(0, "LD_PRELOAD=");
                arg_list.push_back(ldpreloadstr);

                if (!context->config.strace_events.empty()) {
                    arg_list.push_back("-e");
                    arg_list.push_back(context->config.strace_events);
                }
                break;
            }
            }
        }

        /* If MacOS app, insert the real executable */
        if (macappflag) {
            arg_list.push_back(extractMacOSExecutable(context->gameexecutable));
        }
        else {
            arg_list.push_back(context->gameexecutable);
        }
    }

    return arg_list;
}

void GameThread::launch(Context *context)
{
    /* Set where stderr of the game, where the logs go, is redirected. Done
     * first, as the environment is changed below (TZ is set to UTC, and the
     * name of the log file has the local time). */
    LogOutput::redirectStderr(context);

    /* Detect the game executable arch and handle 32-bit game on 64-bit arch case */
    int gameArch = AutoDetect::arch(context);

    /* Set all environment variables */
    set_env_variables(context, gameArch);
    
    /* Tries to detect a library folder within the game directory */
#ifdef __unix__
    AutoDetect::game_libraries(context);
#endif

    /* Build the argument list for running the game */
    std::list<std::string> arg_list = build_arg_list(context, gameArch);

    /* Argument string for sh */
    std::ostringstream sharg;

    /* Prepend LD_PRELOAD/DYLD_INSERT_LIBRARIES */
    if (!(context->attach_gdb && !isWindowsBinary(gameArch))) {
        /* Set the LD_PRELOAD/DYLD_INSERT_LIBRARIES environment variable to
         * inject our lib to the game */
#ifdef __unix__
        sharg << "LD_PRELOAD=";
#elif defined(__APPLE__) && defined(__MACH__)
        sharg << "DYLD_INSERT_LIBRARIES=";
#endif
        if (!context->old_ld_preload.empty()) {
            sharg << context->libtaspath << ":" << context->old_ld_preload << " ";
        }
        else {
            sharg << context->libtaspath << " ";
        }
        
        /* We need to set DYLD_FORCE_FLAT_NAMESPACE so that we can hook into the game */
#if defined(__APPLE__) && defined(__MACH__)
        sharg << "DYLD_FORCE_FLAT_NAMESPACE=1 ";
#endif
    }

    /* Escape and concatenate arguments */
    for (std::string arg : arg_list) {
        /* Replace all occurrences of `'` with `'\'''` */
        const std::string escape_string = "'\\''";
        size_t pos = arg.find("'");
        while(pos != std::string::npos) {
            arg.replace(pos, 1, escape_string);
            pos = arg.find("'", pos + escape_string.size());
        }

        /* Add to the argument string with enclosed `'` and space */
        sharg << "'" << arg << "' ";
    }

    /* Append the game command-line arguments */
    sharg << context->config.gameargs;

    /* Run the actual game with sh, taking care of splitting arguments */
    execlp("sh", "sh", "-c", sharg.str().c_str(), nullptr);
}

void GameThread::attach(Context *context)
{
    switch (context->config.debugger) {
        case Config::DEBUGGER_GDB: {
            execlp("gdb", "gdb", "-q", "-ex",
                   "handle SIGSYS SIGXFSZ SIGUSR1 SIGUSR2 SIGPWR SIGXCPU SIG34 SIG35 SIG36 nostop noprint",
                   context->gameexecutable.c_str(), "-p", std::to_string(context->game_pid).c_str(), (char *) NULL);
            break;
        }
        case Config::DEBUGGER_LLDB: {
            execlp("lldb", "lldb",
                   "-p", std::to_string(context->game_pid).c_str(), (char *) NULL);
            break;
        }
        case Config::DEBUGGER_STRACE: {
            if (!context->config.strace_events.empty()) {
                execlp("strace", "strace",
                       "-p", std::to_string(context->game_pid).c_str(),
                       "-e", context->config.strace_events.c_str(), (char *) NULL);
            }
            else {
                execlp("strace", "strace",
                       "-p", std::to_string(context->game_pid).c_str(), (char *) NULL);
            }
            break;
        }
    }
}
