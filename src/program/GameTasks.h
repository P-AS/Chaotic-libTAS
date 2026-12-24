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

#ifndef LIBTAS_GAMETASKS_H_INCLUDED
#define LIBTAS_GAMETASKS_H_INCLUDED

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <vector>

/* Work that another thread hands to the game loop thread, the only one that can
 * talk to the game and change the movie while the game is running.
 *
 * A task is a function called at each frame boundary, and repeatedly while the
 * game is paused on one, until it returns true. */
class GameTasks {
public:
    enum State {
        WAITING, // did not run yet
        STARTED, // ran at least once
        DONE,
        DROPPED, // the game was closed before the end of the task
    };

    struct Task {
        std::function<bool()> step;
        State state = WAITING;
        bool executing = false;
    };

    using Handle = std::shared_ptr<Task>;

    /* Accept tasks, when the game is started */
    void open()
    {
        std::scoped_lock lock(mutex);
        accepting = true;
    }

    /* Drop all tasks and refuse new ones, when the game is closed */
    void close()
    {
        std::scoped_lock lock(mutex);
        accepting = false;
        for (Handle& task : tasks)
            task->state = DROPPED;
        tasks.clear();
        changed.notify_all();
    }

    Handle post(std::function<bool()> step)
    {
        std::scoped_lock lock(mutex);
        Handle task = std::make_shared<Task>();
        task->step = std::move(step);
        if (accepting) {
            tasks.push_back(task);
            has_new = true;
        }
        else {
            task->state = DROPPED;
        }
        changed.notify_all();
        return task;
    }

    /* Wait for the end of the task, or for the timeout, and return its state */
    State wait(const Handle& task, std::chrono::milliseconds timeout)
    {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, timeout, [&] { return task->state >= DONE; });
        return task->state;
    }

    /* Remove a task. It is not running anymore when this returns */
    void cancel(const Handle& task)
    {
        std::unique_lock lock(mutex);
        tasks.remove(task);
        changed.wait(lock, [&] { return !task->executing; });
    }

    /* Run all tasks once. Called by the game loop thread. Returns if there was
     * any task */
    bool run()
    {
        std::unique_lock lock(mutex);
        has_new = false;
        if (tasks.empty())
            return false;

        const std::vector<Handle> current(tasks.begin(), tasks.end());
        for (const Handle& task : current) {
            /* It may have been cancelled in the meantime */
            if (std::find(tasks.begin(), tasks.end(), task) == tasks.end())
                continue;

            task->state = STARTED;
            task->executing = true;
            lock.unlock();
            bool done = task->step();
            lock.lock();
            task->executing = false;
            if (done) {
                task->state = DONE;
                tasks.remove(task);
            }
            changed.notify_all();
        }
        return true;
    }

    /* Sleep until a task is posted, at most for the given duration */
    void waitForNew(std::chrono::milliseconds duration)
    {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, duration, [&] { return has_new; });
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    std::list<Handle> tasks;
    bool accepting = false;
    bool has_new = false;
};

#endif
