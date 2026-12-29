/*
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

#ifndef LIBTAS_REMOTECONTROL_H_INCLUDED
#define LIBTAS_REMOTECONTROL_H_INCLUDED

#include <QByteArray>
#include <QJsonObject>
#include <cstdint>
#include <sys/types.h>

#include "../shared/inputs/AllInputs.h"

class GameEvents;
class MovieFile;
struct Context;

/* Optional local control connection, owned exclusively by the game-loop thread.
 * Never reads or writes the game/library socket directly. */
class RemoteControl {
public:
    RemoteControl(Context& context, GameEvents& events, MovieFile& movie);
    ~RemoteControl();
    RemoteControl(const RemoteControl&) = delete;
    RemoteControl& operator=(const RemoteControl&) = delete;

    /* Called at a frame boundary; returns GameEvents::ReturnFlag bits. */
    int poll();
    const AllInputs* takeInputs();

    /* Replace device state while retaining misc frame metadata. */
    static void applyInputs(AllInputs& target, const AllInputs& replacement);

private:
    Context& context;
    GameEvents& events;
    MovieFile& movie;
    int listener = -1;
    int client = -1;
    QByteArray path, inputBuffer, outputBuffer;
    dev_t socketDevice = 0;
    ino_t socketInode = 0;

    enum OverrideMode { OFF, ONCE, HOLD };
    OverrideMode overrideMode = OFF;
    AllInputs overrideInputs;
    bool stepping = false;
    bool stepHasInputs = false;
    AllInputs stepInputs;
    uint64_t stepTarget = 0;
    uint64_t expectedFrame = 0;
    QJsonValue stepId;

    void disconnect();
    void flush();
    void reply(QJsonObject response, const QJsonValue& id);
    QJsonObject handle(const QJsonObject& request, bool& defer, bool& advance);
    QJsonObject status() const;
    bool parseInputs(const QJsonValue& value, AllInputs& inputs, QString& error) const;
};

#endif
