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

#include "sleepwrappers.h"

#include "logging.h"
#include "checkpoint/ThreadManager.h"
#include "DeterministicTimer.h"
#include "backtrace.h"
#include "GlobalState.h"
#include "hook.h"
#include "UnityHacks.h"
#include "global.h"
#include "frame.h"
#include "dlhook.h"
#include "sdl/sdlversion.h" // get_sdlversion()

#include <cstring>
#include <dlfcn.h>
#include <sched.h> // sched_yield()
#include <execinfo.h>

namespace libtas {

DEFINE_ORIG_POINTER(nanosleep)

/* Advance time when sleep call, depending on config and main thread.
 * Returns if the call was transfered.
 */
void transfer_sleep(const struct timespec &ts, struct timespec *rem)
{
    /* Sleeps of secondary threads end when the game time has advanced by their
     * duration, so that they don't add to the delay that the main thread must
     * pay with frame boundaries. With several threads that sleep in a loop,
     * the delay would grow faster than the main thread can pay it. */
    if (DeterministicTimer::get().othersWaitForTime() && !ThreadManager::isMainThread()) {
        DeterministicTimer::get().waitDeterministicDelay(ts);
        return;
    }

    /* Skip sleeping when main thread and fast-forwarding */
    if (!ThreadManager::isMainThread() || !Global::shared_config.fastforward) {
        LINK_NAMESPACE_GLOBAL(nanosleep);
        orig::nanosleep(&ts, rem);
    }

    if (ts.tv_sec == 0 && ts.tv_nsec == 0)
        return;

    /* Enforce SLEEP_NEVER on Unity games */
    if (UnityHacks::isUnity())
        return;

    switch (Global::shared_config.sleep_handling) {
        case SharedConfig::SLEEP_NEVER:
            return;
        case SharedConfig::SLEEP_MAIN:
            if (!ThreadManager::isMainThread())
                return;
            /* Pass through */
        case SharedConfig::SLEEP_OTHERS_WAIT:
            if (DeterministicTimer::get().othersWaitForTime()) {
                DeterministicTimer::get().addDelaySynced(ts);
                return;
            }
            /* Pass through */
        case SharedConfig::SLEEP_ALWAYS:
            DeterministicTimer::get().addDelay(ts);
            NATIVECALL(sched_yield());
            return;
    }
}

/* Override */ void SDL_Delay(unsigned int sleep)
{
    LINK_NAMESPACE_GLOBAL(nanosleep);

    struct timespec ts;
    ts.tv_sec = sleep / 1000;
    ts.tv_nsec = (sleep % 1000) * 1000000;

    if (GlobalState::isNative()) {
        orig::nanosleep(&ts, NULL);
        return;
    }

    LOGTRACE(LCF_SDL | LCF_SLEEP, "%s call - sleep for %d ms", __func__, sleep);

    transfer_sleep(ts, NULL);
}

/* Override */ void SDL_DelayNS(Uint64 ns)
{
    LINK_NAMESPACE_GLOBAL(nanosleep);

    struct timespec ts;
    ts.tv_sec = ns / 1000000000;
    ts.tv_nsec = ns % 1000000000;

    if (GlobalState::isNative()) {
        orig::nanosleep(&ts, NULL);
        return;
    }

    LOGTRACE(LCF_SDL | LCF_SLEEP, "%s call - sleep for %d.%09d sec", __func__, ts.tv_sec, ts.tv_nsec);

    transfer_sleep(ts, NULL);
}

/* Override */ void SDL_DelayPrecise(Uint64 ns)
{
    /* SDL busy-waits the end of the delay on its own clock, which is not the
     * game time. Sleeping the whole delay is the same for the game. */
    SDL_DelayNS(ns);
}

/* Override */ int usleep(useconds_t usec)
{
    LINK_NAMESPACE_GLOBAL(nanosleep);

    struct timespec ts;
    ts.tv_sec = usec / 1000000;
    ts.tv_nsec = (usec % 1000000) * 1000;

    if (GlobalState::isNative())
        return orig::nanosleep(&ts, NULL);

    LOGTRACE(LCF_SLEEP, "%s call - sleep for %d us", __func__, usec);

     /* A bit hackish: Disable sleeps from nvidia driver */
    if (usec && ThreadManager::isMainThread()) {

        void* return_address =  __builtin_return_address(0);
        char** symbols = backtrace_symbols(&return_address, 1);
        if (symbols != nullptr) {
            if (strstr(symbols[0], "libGLX_nvidia.so")) {
                orig::nanosleep(&ts, NULL);
                free(symbols);
                return 0;
            }
            free(symbols);
        }
    }
    
    transfer_sleep(ts, NULL);
    return 0;
}

/* Return if a sleep was called from inside the SDL3 library of an SDL3 game.
 * The delay functions of SDL are hooked, so these are only the waits of SDL
 * itself, such as for the window manager in SDL_SyncWindow().
 * The caller is checked first: a game without SDL never gets a version, so
 * get_sdlversion() would detect it again (and log an error) at each sleep. */
static bool isSDL3Internal(void* caller)
{
    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname)
        return false;
    if (!strstr(info.dli_fname, "libSDL3"))
        return false;
    return get_sdlversion() == 3;
}

/* The private SDL libraries of sdl2-compat and sdl12-compat sleep internally where
 * the regular SDL library doesn't, for example when creating a window, and so
 * does SDL3, which waits in steps of 10 ms for the window manager where SDL2
 * blocks on an event. Adding these to the game time would add non-draw frames
 * and desync movies, so they must not count. If the main thread keeps sleeping
 * there, it may be waiting for a timeout, so we let them count to prevent a
 * softlock. */
static bool isSDLCompatInternalSleep(void* caller)
{
    if (!isSDLCompatInternal(caller) && !isSDL3Internal(caller))
        return false;

    if (!ThreadManager::isMainThread())
        return true;

    static uint64_t last_framecount = 0;
    static int count = 0;
    if (last_framecount != framecount) {
        last_framecount = framecount;
        count = 0;
    }
    return ++count <= 100;
}

/* Override */ int nanosleep (const struct timespec *requested_time, struct timespec *remaining)
{
    LINK_NAMESPACE_GLOBAL(nanosleep);

    if (GlobalState::isNative()) {
        return orig::nanosleep(requested_time, remaining);
    }

    LOGTRACE(LCF_SLEEP, "%s call - sleep for %d.%09d sec", __func__, requested_time->tv_sec, requested_time->tv_nsec);

    if (isSDLCompatInternalSleep(__builtin_return_address(0)))
        return orig::nanosleep(requested_time, remaining);

    transfer_sleep(*requested_time, remaining);
    return 0;
}

/* Override */ int clock_nanosleep (clockid_t clock_id, int flags,
			    const struct timespec *req,
			    struct timespec *rem)
{
    RETURN_IF_NATIVE(clock_nanosleep, (clock_id, flags, req, rem), nullptr);

    TimeHolder sleeptime;
    sleeptime = *req;
    if (flags == 0) {
        /* time is relative */
    }
    else {
        /* time is absolute */
        struct timespec curtime = DeterministicTimer::get().getTicks();
        sleeptime -= curtime;
    }
    
    LOGTRACE(LCF_SLEEP, "%s call - sleep for %d.%09d sec", __func__, sleeptime.tv_sec, sleeptime.tv_nsec);

    transfer_sleep(sleeptime, rem);
    return 0;
}

/* Override */ int sched_yield(void) __THROW
{
    RETURN_IF_NATIVE(sched_yield, (), nullptr);

    LOGTRACE_SIMPLE(LCF_SLEEP);

    if (Global::shared_config.game_specific_timing & SharedConfig::GC_TIMING_CELESTE) {
        if (ThreadManager::isMainThread())
            DeterministicTimer::get().fakeAdvanceTimer({0, 1000000});
    }

    RETURN_NATIVE(sched_yield, (), nullptr);
}

}
