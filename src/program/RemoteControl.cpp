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

#ifdef __linux__

#include "RemoteControl.h"

#include "Context.h"
#include "GameEvents.h"
#include "movie/MovieFile.h"
#include "movie/MovieFileInputs.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <X11/Xlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <algorithm>
#include <initializer_list>
#include <utility>

namespace {
constexpr int MAX_MESSAGE = 1024 * 1024;
constexpr int MAX_STEPS = 100000;
constexpr int HANDLED = GameEvents::RETURN_FLAG_EVENT | GameEvents::RETURN_FLAG_UPDATE;

QJsonObject failure(const QString& error)
{
    return {{"ok", false}, {"error", error}};
}

bool integer(const QJsonValue& v, double min, double max, double& out)
{
    if (!v.isDouble())
        return false;
    out = v.toDouble();
    return std::isfinite(out) && out >= min && out <= max && std::floor(out) == out;
}

bool fields(const QJsonObject& object, std::initializer_list<QString> allowed)
{
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end())
            return false;
    return true;
}
}

RemoteControl::RemoteControl(Context& c, GameEvents& e, MovieFile& m)
    : context(c), events(e), movie(m)
{
    overrideInputs.clear();
    stepInputs.clear();
    const QByteArray requested = qgetenv("LIBTAS_CONTROL_SOCKET");
    if (requested.isEmpty())
        return;

    /* Only use an absolute path in a private directory owned by this user.
     * Never unlink an existing socket on startup. */
    sockaddr_un addr{};
    const QByteArray directory = requested.left(requested.lastIndexOf('/'));
    struct stat st{};
    if (!requested.startsWith('/') || requested.size() >= int(sizeof(addr.sun_path)) ||
            directory.isEmpty() || stat(directory.constData(), &st) != 0 ||
            !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077)) {
        std::cerr << "libTAS control: use an absolute socket path in a user-owned private directory\n";
        return;
    }
    listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0) {
        std::cerr << "libTAS control: socket: " << strerror(errno) << '\n';
        return;
    }
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, requested.constData(), size_t(requested.size()) + 1);
    if (bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::cerr << "libTAS control: bind: " << strerror(errno) << '\n';
        close(listener);
        listener = -1;
        return;
    }
    path = requested;
    if (lstat(path.constData(), &st) == 0) {
        socketDevice = st.st_dev;
        socketInode = st.st_ino;
    }
    if (chmod(path.constData(), 0600) != 0 || listen(listener, 1) != 0) {
        std::cerr << "libTAS control: listen/chmod: " << strerror(errno) << '\n';
        close(listener);
        listener = -1;
        unlink(path.constData());
        path.clear();
        return;
    }
    std::cerr << "libTAS control listening at " << path.constData() << '\n';
}

RemoteControl::~RemoteControl()
{
    disconnect();
    if (listener >= 0)
        close(listener);
    struct stat st{};
    if (!path.isEmpty() && lstat(path.constData(), &st) == 0 &&
            S_ISSOCK(st.st_mode) && st.st_dev == socketDevice && st.st_ino == socketInode)
        unlink(path.constData());
}

void RemoteControl::disconnect()
{
    if (client >= 0)
        close(client);
    client = -1;
    inputBuffer.clear();
    outputBuffer.clear();
    overrideMode = OFF;
    stepping = false;
    stepHasInputs = false;
    stepId = QJsonValue();
}

void RemoteControl::flush()
{
    if (client < 0 || outputBuffer.isEmpty())
        return;
    const ssize_t n = send(client, outputBuffer.constData(), size_t(outputBuffer.size()), MSG_NOSIGNAL);
    if (n > 0)
        outputBuffer.remove(0, int(n));
    else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
        disconnect();
}

void RemoteControl::reply(QJsonObject response, const QJsonValue& id)
{
    if (!id.isUndefined())
        response.insert("id", id);
    outputBuffer += QJsonDocument(response).toJson(QJsonDocument::Compact) + '\n';
    flush();
}

QJsonObject RemoteControl::status() const
{
    /* Qt 5 JSON numbers are doubles. Use strings for exact 64-bit counters. */
    return {{"ok", true}, {"frame", QString::number(qulonglong(context.framecount))},
            {"movie_frames", QString::number(qulonglong(movie.inputs->nbFrames()))},
            {"running", context.config.sc.running != 0},
            {"recording", int(context.config.sc.recording)}};
}

int RemoteControl::poll()
{
    if (listener < 0 || context.status != Context::ACTIVE)
        return 0;
    if (client < 0) {
        client = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0)
            return 0;
    }

    /* Read bounded chunks even during a step, so disconnects cancel overrides
     * and pending advances. No network read/write can wait on a client. */
    char buffer[16384];
    const ssize_t n = recv(client, buffer, sizeof(buffer), 0);
    if (n > 0) {
        inputBuffer.append(buffer, int(n));
        if (inputBuffer.size() > MAX_MESSAGE) {
            disconnect();
            return 0;
        }
    }
    else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
        disconnect();
        return 0;
    }

    flush();
    if (client < 0)
        return 0;

    if (stepping) {
        if (context.framecount != expectedFrame) {
            events.remotePause();
            stepping = false;
            stepHasInputs = false;
            reply(failure("Unexpected frame boundary during step"), stepId);
            return HANDLED;
        }
        if (context.framecount == stepTarget) {
            if (context.config.sc.running || context.config.sc.fastforward || context.seek_frame)
                events.remotePause();
            stepping = false;
            stepHasInputs = false;
            reply(status(), stepId);
            return HANDLED;
        }
        ++expectedFrame;
        return HANDLED | GameEvents::RETURN_FLAG_ADVANCE;
    }

    if (!outputBuffer.isEmpty())
        return 0;
    const int newline = inputBuffer.indexOf('\n');
    if (newline < 0)
        return 0;

    const QByteArray line = inputBuffer.left(newline);
    inputBuffer.remove(0, newline + 1);
    QJsonParseError error{};
    const auto doc = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        reply(failure("Expected a JSON object"), QJsonValue(QJsonValue::Undefined));
        return HANDLED;
    }
    const QJsonObject request = doc.object();
    const QJsonValue id = request.value("id");
    if (!id.isUndefined() && !id.isString() && !id.isDouble() && !id.isNull()) {
        reply(failure("id must be a string, number or null"), QJsonValue(QJsonValue::Undefined));
        return HANDLED;
    }

    movie.inputs->processPendingActions();
    bool defer = false, advance = false;
    QJsonObject response = handle(request, defer, advance);
    if (!defer)
        reply(response, id);
    return HANDLED | (advance ? GameEvents::RETURN_FLAG_ADVANCE : 0);
}

void RemoteControl::applyInputs(AllInputs& target, const AllInputs& replacement)
{
    auto misc = std::move(target.misc);
    target = replacement;
    target.misc = std::move(misc);
}

const AllInputs* RemoteControl::takeInputs()
{
    if (stepping && stepHasInputs)
        return &stepInputs;
    if (overrideMode == OFF)
        return nullptr;
    if (overrideMode == ONCE)
        overrideMode = OFF;
    return &overrideInputs;
}

bool RemoteControl::parseInputs(const QJsonValue& value, AllInputs& out, QString& error) const
{
    out.clear();
    if (!value.isObject()) {
        error = "inputs must be an object";
        return false;
    }
    const auto o = value.toObject();
    if (!fields(o, {"keys", "mouse", "controllers"})) {
        error = "Unknown input field";
        return false;
    }
    if (o.contains("keys")) {
        const auto keys = o.value("keys").toArray();
        if (!o.value("keys").isArray() || keys.size() > AllInputs::MAXKEYS) {
            error = "keys must be an array of at most 16 keysyms";
            return false;
        }
        int i = 0;
        for (const auto& key : keys) {
            double num;
            uint32_t sym;
            if (key.isString()) {
                const auto name = key.toString().toLatin1();
                auto ks = XStringToKeysym(name.constData());
                if (ks == NoSymbol || ks > std::numeric_limits<uint32_t>::max()) {
                    error = "Unknown X11 keysym: " + key.toString();
                    return false;
                }
                sym = uint32_t(ks);
            } else if (integer(key, 1, std::numeric_limits<uint32_t>::max(), num)) {
                sym = uint32_t(num);
            } else {
                error = "Invalid keysym";
                return false;
            }
            if (std::find(out.keyboard.begin(), out.keyboard.begin() + i, sym) != out.keyboard.begin() + i) {
                error = "Duplicate keysym";
                return false;
            }
            out.keyboard[i++] = sym;
        }
    }

    if (context.config.sc.mouse_support) {
        out.pointer.reset(new MouseInputs{});
        out.pointer->clear();
    }
    if (o.contains("mouse")) {
        if (!out.pointer || !o.value("mouse").isObject()) {
            error = "mouse must be an object and mouse support must be enabled";
            return false;
        }
        const auto mouse = o.value("mouse").toObject();
        if (!fields(mouse, {"x","y","wheel","mode","buttons"})) {
            error = "Unknown mouse field";
            return false;
        }
        const char* names[] = {"x", "y", "wheel", "buttons"};
        int* values[] = {&out.pointer->x, &out.pointer->y, &out.pointer->wheel};
        for (int i = 0; i < 4; ++i) {
            if (!mouse.contains(names[i]))
                continue;
            double n;
            if (!integer(mouse.value(names[i]), i == 3 ? 0 : std::numeric_limits<int>::min(),
                         i == 3 ? 31 : std::numeric_limits<int>::max(), n)) {
                error = "Invalid mouse field";
                return false;
            }
            if (i == 3)
                out.pointer->mask = unsigned(n);
            else
                *values[i] = int(n);
        }
        if (mouse.contains("mode")) {
            const QString mode = mouse.value("mode").toString();
            if (mode != "absolute" && mode != "relative") {
                error = "Mouse mode must be absolute or relative";
                return false;
            }
            out.pointer->mode = mode == "relative" ? SingleInput::POINTER_MODE_RELATIVE : SingleInput::POINTER_MODE_ABSOLUTE;
        }
    }

    const int count = std::min(int(context.config.sc.nb_controllers), int(AllInputs::MAXJOYS));
    for (int i = 0; i < count; ++i) {
        out.controllers[i].reset(new ControllerInputs{});
        out.controllers[i]->clear();
    }
    if (o.contains("controllers")) {
        const auto controllers = o.value("controllers").toArray();
        if (!o.value("controllers").isArray() || controllers.size() > count) {
            error = "controllers must be an array within the configured controller count";
            return false;
        }
        for (int i = 0; i < controllers.size(); ++i) {
            const auto v = controllers.at(i);
            if (v.isNull())
                continue;
            const auto c = v.toObject();
            if (!v.isObject() || !fields(c, {"buttons","axes"})) {
                error = "Invalid controller object";
                return false;
            }
            double n;
            if (c.contains("buttons")) {
                if (!integer(c.value("buttons"), 0, 65535, n)) {
                    error = "Invalid controller button bitmask";
                    return false;
                }
                out.controllers[i]->buttons = static_cast<unsigned short>(n);
            }
            if (c.contains("axes")) {
                const auto axes = c.value("axes").toArray();
                if (!c.value("axes").isArray() || axes.size() != ControllerInputs::MAXAXES) {
                    error = "axes must contain six values";
                    return false;
                }
                for (int j = 0; j < axes.size(); ++j) {
                    if (!integer(axes.at(j), -32768, 32767, n)) {
                        error = "Invalid controller axis";
                        return false;
                    }
                    out.controllers[i]->axes[j] = static_cast<short>(n);
                }
            }
        }
    }
    return true;
}

QJsonObject RemoteControl::handle(const QJsonObject& r, bool& defer, bool& advance)
{
    const QString cmd = r.value("cmd").toString();
    if (cmd == "status")
        return status();

    if (cmd == "pause") {
        events.remotePause();
        return status();
    }
    if (cmd == "resume") {
        if (!context.config.sc.running) {
            QString error;
            events.remoteHotkey(HOTKEY_PLAYPAUSE, true, error);
        }
        return status();
    }

    if (cmd == "save_state" || cmd == "load_state" || cmd == "load_branch") {
        double slot;
        if (!integer(r.value("slot"), 1, 10, slot))
            return failure("slot must be an integer from 1 through 10");
        events.remotePause();
        QString error;
        HotKeyType base = cmd == "save_state" ? HOTKEY_SAVESTATE1 :
                          cmd == "load_state" ? HOTKEY_LOADSTATE1 : HOTKEY_LOADBRANCH1;
        events.remoteHotkey(base + int(slot) - 1, true, error);
        if (!error.isEmpty())
            return failure(error);
        if (cmd != "save_state")
            overrideMode = OFF;
        auto result = status();
        result.insert("slot", int(slot));
        return result;
    }

    if (cmd == "hotkey") {
        const QString name = r.value("name").toString();
        HotKeyType key;
        if (name == "play_pause") key = HOTKEY_PLAYPAUSE;
        else if (name == "fastforward") key = HOTKEY_FASTFORWARD;
        else if (name == "toggle_fastforward") key = HOTKEY_TOGGLE_FASTFORWARD;
        else if (name == "read_write") key = HOTKEY_READWRITE;
        else if (name == "screenshot") key = HOTKEY_SCREENSHOT;
        else if (name == "toggle_encode") key = HOTKEY_TOGGLE_ENCODE;
        else return failure("Unknown hotkey; use step or save/load commands for those actions");
        if (r.contains("pressed") && !r.value("pressed").isBool())
            return failure("pressed must be boolean");
        const bool pressed = r.value("pressed").toBool(true);
        if (!pressed && key != HOTKEY_FASTFORWARD)
            return failure("Only fastforward supports release");
        QString error;
        events.remoteHotkey(key, pressed, error);
        if (!error.isEmpty())
            return failure(error);
        return status();
    }

    if (cmd == "release_inputs") {
        overrideMode = OFF;
        return status();
    }
    if (cmd == "set_inputs" || cmd == "hold_inputs" || cmd == "clear_inputs") {
        AllInputs inputs;
        QString error;
        if (!parseInputs(cmd == "clear_inputs" ? QJsonValue(QJsonObject{}) : r.value("inputs"), inputs, error))
            return failure(error);
        if (context.framecount > movie.inputs->nbFrames())
            return failure("Cannot record an override after a gap in movie inputs");
        overrideInputs = inputs;
        overrideMode = cmd == "hold_inputs" ? HOLD : ONCE;
        return status();
    }

    if (cmd == "step") {
        double n = 1;
        if (r.contains("frames") && !integer(r.value("frames"), 1, MAX_STEPS, n))
            return failure("frames must be an integer from 1 through 100000");
        if (context.framecount > std::numeric_limits<uint64_t>::max() - uint64_t(n))
            return failure("Frame counter overflow");
        if ((r.contains("inputs") || overrideMode != OFF) &&
                context.framecount > movie.inputs->nbFrames())
            return failure("Cannot record an override after a gap in movie inputs");
        if (r.contains("inputs")) {
            AllInputs inputs;
            QString error;
            if (!parseInputs(r.value("inputs"), inputs, error))
                return failure(error);
            stepInputs = inputs;
            stepHasInputs = true;
        } else {
            stepHasInputs = false;
        }
        events.remotePause();
        stepping = true;
        stepTarget = context.framecount + uint64_t(n);
        expectedFrame = context.framecount + 1;
        stepId = r.value("id");
        defer = advance = true;
        return {};
    }

    if (cmd == "get_inputs") {
        double n;
        if (!integer(r.value("frame"), 0, 9007199254740991.0, n) ||
                uint64_t(n) >= movie.inputs->nbFrames())
            return failure("frame must identify an existing movie frame");
        const AllInputs frame = movie.inputs->getInputs(uint64_t(n));
        QJsonArray keys;
        for (auto key : frame.keyboard) {
            if (key)
                keys.append(double(key));
        }
        QJsonObject input{{"keys", keys}};
        if (frame.pointer) {
            const auto& m = *frame.pointer;
            if (context.config.sc.mouse_support)
                input.insert("mouse", QJsonObject{{"x", m.x}, {"y", m.y}, {"wheel", m.wheel},
                    {"buttons", double(m.mask)}, {"mode", m.mode == SingleInput::POINTER_MODE_RELATIVE ?
                    QStringLiteral("relative") : QStringLiteral("absolute")}});
        }
        QJsonArray controllers;
        for (int i = 0; i < context.config.sc.nb_controllers && i < AllInputs::MAXJOYS; ++i) {
            if (!frame.controllers[i]) {
                controllers.append(QJsonValue(QJsonValue::Null));
                continue;
            }
            const auto& c = *frame.controllers[i];
            QJsonArray axes;
            for (auto axis : c.axes)
                axes.append(int(axis));
            controllers.append(QJsonObject{{"buttons", int(c.buttons)}, {"axes", axes}});
        }
        input.insert("controllers", controllers);
        return {{"ok", true}, {"frame", QString::number(qulonglong(n))}, {"inputs", input}};
    }

    if (cmd == "replace_frames") {
        if (context.config.sc.running || context.config.sc.recording != SharedConfig::RECORDING_READ)
            return failure("Pause in movie playback mode before replacing frames");
        double start;
        if (!integer(r.value("start"), 0, 9007199254740991.0, start) ||
                !r.value("inputs").isArray())
            return failure("Expected a zero-based start and an array of input objects");
        const auto array = r.value("inputs").toArray();
        const uint64_t pos = uint64_t(start), size = movie.inputs->nbFrames();
        if (array.isEmpty() || array.size() > 4096 || pos < context.framecount ||
                pos > size || uint64_t(array.size()) > size - pos)
            return failure("Replacement must cover 1 to 4096 existing, unexecuted movie frames");

        std::vector<AllInputs> frames;
        frames.reserve(array.size());
        for (int i = 0; i < array.size(); ++i) {
            AllInputs inputs;
            QString error;
            if (!parseInputs(array.at(i), inputs, error))
                return failure(QStringLiteral("Input %1: %2").arg(i).arg(error));
            AllInputs frame = movie.inputs->getInputs(pos + uint64_t(i));
            applyInputs(frame, inputs);
            frames.push_back(frame);
        }
        movie.inputs->editInputs(frames, pos);
        movie.inputs->processPendingActions();
        auto result = status();
        result.insert("replaced", array.size());
        return result;
    }

    return failure("Unknown command");
}

#endif // __linux__
