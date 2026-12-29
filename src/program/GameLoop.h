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

#ifndef LIBTAS_GAMELOOP_H_INCLUDED
#define LIBTAS_GAMELOOP_H_INCLUDED

#include <QtCore/QObject>
#include <cstdint>
#include <memory>

#include "GameTasks.h"
#include "movie/MovieFile.h"
#include "../shared/GameInfo.h"

/* Forward declaration */
class GameEvents;
struct Context;
class AllInputs;
class ControllerInputs;

class GameLoop : public QObject {
    Q_OBJECT
public:
    GameLoop(Context *c);
    ~GameLoop();
    void start();

    void killForkProcess();

    MovieFile movie;

    /* Handle hotkeys */
    GameEvents* gameEvents;

    /* Work of other threads to run on this thread, at a frame boundary */
    GameTasks tasks;

    /* Inputs that replace the live inputs (keyboard, mouse, controllers) if
     * set. Only accessed from this thread, by the tasks */
    std::unique_ptr<AllInputs> forced_inputs;

private:
    Context* context;

    /* Last saved/loaded savestate */
    int current_savestate;

    /* Current encoding segment. Sent when game is restarted */
    int encoding_segment = 0;

    /* Fast-forward is disabled because the current frame is marked as such
     * in the movie */
    bool fastforward_blocked = false;

    /* PID of the forked `sh` process which executes the game */
    pid_t fork_pid;

    void init();

    void initProcessMessages();

    bool startFrameMessages();

    /* Hold or let go of the pointer for warping it, based on the current state */
    void updatePointerCapture();

    void sleepSendPreview();

    void processInputs(AllInputs &ai, const AllInputs* remoteInputs = nullptr);

    /* Get the keyboard and mouse inputs of this frame, if the game has the focus.
     * Otherwise, only get the mouse position, if `mouse_read_unfocused` is set. */
    void buildInputs(AllInputs &ai, bool mouse_warp);

    void endFrameMessages(AllInputs &ai);

    void loopExit();
    
signals:
    void uiChanged();
    void newFrame();
    void statusChanged(int status);
    void configChanged();
    void alertToShow(QString str);
    void sharedConfigChanged();
    void askToShow(QString str, void* promise);
    void updateFramerate();

    void showControllerInputs(const ControllerInputs &ci, int controller_id);
    void fillControllerInputs(ControllerInputs &ci, int controller_id);
    void gameInfoChanged(GameInfo game_info);

    /* Signals for notifying the input editor */
    void isInputEditorVisible(bool &isVisible);

    void getRamWatch(std::string &watch);
    
    void getMarkerText(std::string &text);

    void setMarker(int frame, QString text);

    void getTimeTrace(int type, unsigned long long hash, std::string stacktrace);
};

#endif
