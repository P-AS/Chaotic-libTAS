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

#include "McpTools.h"
#include "McpProtocol.h"
#include "McpServer.h"

#include "Context.h"
#include "GameEvents.h"
#include "GameLoop.h"
#include "SaveState.h"
#include "SaveStateList.h"
#include "lua/Callbacks.h"
#include "lua/Main.h"
#include "lua/Print.h"
#include "movie/InputSerialization.h"
#include "movie/MovieFile.h"
#include "ramsearch/MemAccess.h"
#include "ramsearch/MemLayout.h"
#include "ramsearch/MemValue.h"
#include "ui/MainWindow.h"
#include "../shared/messages.h"
#include "../shared/sockethelpers.h"

#include <QtCore/QBuffer>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtGui/QImage>
#include <X11/Xlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <regex>
#include <sstream>
#include <thread>
extern "C" {
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
}

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

/* How long the game has to reach a frame before giving up */
static const std::chrono::seconds GAME_TIMEOUT(30);

static const int MAX_SAMPLES = 2000;
static const int MAX_LUA_LINES = 2000;

/********** Arguments **********/

static int64_t intArg(const QJsonObject& args, const char* name, int64_t def, int64_t min, int64_t max)
{
    const QJsonValue v = args.value(name);
    if (v.isUndefined() || v.isNull())
        return def;
    const double d = v.toDouble(std::nan(""));
    if (!v.isDouble() || d != std::floor(d) || d < min || d > max)
        throw McpError(QString("\"%1\" must be an integer from %2 to %3").arg(name).arg(min).arg(max));
    return static_cast<int64_t>(d);
}

/* Integers above 2^53 are not exact in JSON for many programs */
static QJsonValue number(int64_t v)
{
    if (v > (1LL << 53) || v < -(1LL << 53))
        return QString::number(v);
    return static_cast<double>(v);
}

static QJsonValue number(uint64_t v)
{
    if (v > (1ULL << 53))
        return QString::number(v);
    return static_cast<double>(v);
}

static QString hex(uintptr_t v)
{
    return "0x" + QString::number(static_cast<qulonglong>(v), 16);
}

/* Integer given as a number, or as decimal or hexadecimal text */
static std::optional<int64_t> toInteger(const QJsonValue& v)
{
    if (v.isDouble() && v.toDouble() == std::floor(v.toDouble()) && std::fabs(v.toDouble()) < 1e18)
        return static_cast<int64_t>(v.toDouble());
    if (!v.isString())
        return {};

    QString s = v.toString().trimmed();
    const bool negative = s.startsWith('-');
    if (negative)
        s.remove(0, 1);
    bool ok;
    const qulonglong u = s.startsWith("0x", Qt::CaseInsensitive) ? s.mid(2).toULongLong(&ok, 16) : s.toULongLong(&ok, 10);
    if (!ok)
        return {};
    return negative ? -static_cast<int64_t>(u) : static_cast<int64_t>(u);
}

/********** Memory **********/

static const std::vector<std::pair<const char*, int>> VALUE_TYPES = {
    {"u8", RamUnsignedChar}, {"s8", RamChar}, {"u16", RamUnsignedShort}, {"s16", RamShort},
    {"u32", RamUnsignedInt}, {"s32", RamInt}, {"u64", RamUnsignedLong}, {"s64", RamLong},
    {"f32", RamFloat}, {"f64", RamDouble}};

static int typeArg(const QJsonObject& args)
{
    const QString name = args.value("type").toString();
    for (const auto& [n, type] : VALUE_TYPES) {
        if (name == n)
            return type;
    }
    throw McpError(QString("Unknown type \"%1\"").arg(name));
}

/* Call a function with a reference to the member of the type */
template<class F> static auto withMember(MemValueType& v, int type, F f)
{
    switch (type) {
        case RamUnsignedChar: return f(v.v_uint8_t);
        case RamChar: return f(v.v_int8_t);
        case RamUnsignedShort: return f(v.v_uint16_t);
        case RamShort: return f(v.v_int16_t);
        case RamUnsignedInt: return f(v.v_uint32_t);
        case RamInt: return f(v.v_int32_t);
        case RamUnsignedLong: return f(v.v_uint64_t);
        case RamLong: return f(v.v_int64_t);
        case RamFloat: return f(v.v_float);
        default: return f(v.v_double);
    }
}

static QJsonValue valueToJson(MemValueType v, int type)
{
    return withMember(v, type, [](auto& m) -> QJsonValue {
        using T = std::decay_t<decltype(m)>;
        if constexpr (std::is_floating_point_v<T>) {
            /* JSON has no infinity or NaN */
            if (!std::isfinite(m))
                return QString::number(static_cast<double>(m));
            /* The shortest number that gives the same float */
            if constexpr (std::is_same_v<T, float>)
                return QString::number(m, 'g', 9).toDouble();
            return static_cast<double>(m);
        }
        else if constexpr (std::is_signed_v<T>)
            return number(static_cast<int64_t>(m));
        else
            return number(static_cast<uint64_t>(m));
    });
}

static MemValueType valueArg(const QJsonValue& v, int type)
{
    MemValueType value = {};
    withMember(value, type, [&](auto& m) {
        using T = std::decay_t<decltype(m)>;
        if constexpr (std::is_floating_point_v<T>) {
            bool ok = v.isDouble();
            m = static_cast<T>(v.isDouble() ? v.toDouble() : v.toString().toDouble(&ok));
            if (!ok)
                throw McpError("The value must be a number");
        }
        else {
            const std::optional<int64_t> i = toInteger(v);
            if (!i)
                throw McpError("The value must be an integer");
            m = static_cast<T>(*i);
            const bool negative = v.isDouble() ? (v.toDouble() < 0) : v.toString().trimmed().startsWith('-');
            if (static_cast<int64_t>(m) != *i || (std::is_unsigned_v<T> && negative) ||
                (std::is_signed_v<T> && sizeof(T) == 8 && !negative && *i < 0))
                throw McpError("The value does not fit in the type");
        }
    });
    return value;
}

/* Address, with the offsets of a pointer chain */
struct Address {
    uintptr_t base = 0;
    std::vector<int64_t> offsets;

    uintptr_t resolve() const
    {
        uintptr_t addr = base;
        for (int64_t offset : offsets) {
            bool valid = false;
            const uintptr_t pointer = MemAccess::readAddr(reinterpret_cast<void*>(addr), &valid);
            if (!valid)
                throw McpError(QString("Could not read a pointer at %1").arg(hex(addr)));
            addr = pointer + offset;
        }
        return addr;
    }
};

static uintptr_t addressValue(const QJsonValue& v)
{
    if (const std::optional<int64_t> i = toInteger(v))
        return static_cast<uintptr_t>(*i);

    const QString s = v.toString().trimmed();
    static const std::regex format("(.+)([+-])(0[xX])?([0-9a-fA-F]+)");
    std::smatch match;
    const std::string str = s.toStdString();
    std::string file = str;
    uint64_t offset = 0;
    bool negative = false;
    if (std::regex_match(str, match, format)) {
        file = match[1];
        negative = (match[2] == "-");
        offset = std::stoull(match[4], nullptr, match[3].matched ? 16 : 10);
    }
    if (file.empty())
        throw McpError("The address is not valid");

    /* Same as BaseAddresses, whose list is not protected against threads */
    MemLayout layout;
    MemSection section;
    while (layout.nextSection(MemSection::MemAll, 0, section)) {
        if (std::filesystem::path(section.filename).filename() == file)
            return negative ? (section.addr - offset) : (section.addr + offset);
    }
    throw McpError(QString("\"%1\" is not an address, and no file with that name is mapped in the game. See list_memory").arg(s));
}

static Address addressArg(const QJsonObject& args)
{
    Address address;
    address.base = addressValue(args.value("address"));
    const QJsonArray offsets = args.value("offsets").toArray();
    for (const QJsonValue& v : offsets) {
        const std::optional<int64_t> offset = toInteger(v);
        if (!offset)
            throw McpError("The offsets must be integers");
        address.offsets.push_back(*offset);
    }
    return address;
}

static MemValueType readValue(uintptr_t addr, int type)
{
    MemValueType value = {};
    const size_t size = MemValue::type_size(type);
    if (MemAccess::read(&value, reinterpret_cast<void*>(addr), size) != size)
        throw McpError(QString("Could not read the memory at %1").arg(hex(addr)));
    return value;
}

/* Value to read at each frame */
struct Read {
    QString name;
    Address address;
    int type;
};

static std::vector<Read> readsArg(const QJsonObject& args)
{
    std::vector<Read> reads;
    const QJsonArray list = args.value("read").toArray();
    for (const QJsonValue& v : list) {
        const QJsonObject o = v.toObject();
        Read read;
        read.address = addressArg(o);
        read.type = typeArg(o);
        read.name = o.value("name").toString(o.value("address").toVariant().toString());
        reads.push_back(read);
    }
    return reads;
}

/* A value may not be readable on some frames only, so this is not an error */
static QJsonObject readAll(const std::vector<Read>& reads)
{
    QJsonObject values;
    for (const Read& read : reads) {
        try {
            values[read.name] = valueToJson(readValue(read.address.resolve(), read.type), read.type);
        }
        catch (const McpError&) {
            values[read.name] = QJsonValue::Null;
        }
    }
    return values;
}

template<class T> static bool compareValues(const QString& op, T a, T b)
{
    if (op == "eq") return a == b;
    if (op == "ne" || op == "changed") return a != b;
    if (op == "lt") return a < b;
    if (op == "gt") return a > b;
    if (op == "le") return a <= b;
    return a >= b;
}

static const QStringList COMPARES = {"eq", "ne", "lt", "gt", "le", "ge"};

/********** Inputs **********/

static const std::vector<const char*> BUTTONS = {"A", "B", "X", "Y", "Back", "Guide", "Start",
    "LeftStick", "RightStick", "LeftShoulder", "RightShoulder", "Up", "Down", "Left", "Right"};
static const std::vector<const char*> AXES = {"LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger"};

static int indexOf(const std::vector<const char*>& names, const QString& name)
{
    for (size_t i = 0; i < names.size(); i++) {
        if (name.compare(names[i], Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

static void checkKeys(const QJsonObject& object, const QStringList& allowed)
{
    for (const QString& key : object.keys()) {
        if (!allowed.contains(key))
            throw McpError(QString("Unknown input \"%1\". Expected: %2").arg(key, allowed.join(", ")));
    }
}

static AllInputs inputArg(const QJsonObject& input, const Config& config)
{
    AllInputs ai;
    ai.clear();
    checkKeys(input, {"keys", "mouse", "controllers", "restart"});

    const QJsonArray keys = input.value("keys").toArray();
    if (keys.size() > AllInputs::MAXKEYS)
        throw McpError(QString("At most %1 keys can be held").arg(AllInputs::MAXKEYS));
    int k = 0;
    for (const QJsonValue& v : keys) {
        KeySym keysym = XStringToKeysym(v.toString().toUtf8().constData());
        if (keysym == NoSymbol)
            throw McpError(QString("Unknown key \"%1\". Use X11 key names, such as Left, space, Return, Shift_L, z").arg(v.toString()));
        /* libTAS stores the symbol of the key without modifiers */
        if (keysym >= XStringToKeysym("A") && keysym <= XStringToKeysym("Z"))
            keysym += XStringToKeysym("a") - XStringToKeysym("A");
        const auto end = ai.keyboard.begin() + k;
        if (std::find(ai.keyboard.begin(), end, static_cast<uint32_t>(keysym)) == end)
            ai.keyboard[k++] = keysym;
    }

    if (input.contains("mouse")) {
        if (!config.sc.mouse_support)
            throw McpError("Mouse support is disabled for this game. It is the setting mouse_support, to be changed before the game is launched");
        const QJsonObject mouse = input.value("mouse").toObject();
        checkKeys(mouse, {"x", "y", "relative", "wheel", "buttons"});
        const int max = std::numeric_limits<int>::max();
        ai.pointer.reset(new MouseInputs{});
        ai.pointer->clear();
        ai.pointer->x = intArg(mouse, "x", 0, -max, max);
        ai.pointer->y = intArg(mouse, "y", 0, -max, max);
        ai.pointer->wheel = intArg(mouse, "wheel", 0, -max, max);
        const bool relative = mouse.contains("relative") ? mouse.value("relative").toBool() : config.sc.mouse_mode_relative;
        ai.pointer->mode = relative ? SingleInput::POINTER_MODE_RELATIVE : SingleInput::POINTER_MODE_ABSOLUTE;
        const QJsonArray buttons = mouse.value("buttons").toArray();
        for (const QJsonValue& v : buttons) {
            if (v.toInt() < 1 || v.toInt() > 5)
                throw McpError("Mouse buttons go from 1 to 5");
            ai.pointer->mask |= 1 << (v.toInt() - 1);
        }
    }

    const QJsonObject controllers = input.value("controllers").toObject();
    for (auto it = controllers.begin(); it != controllers.end(); ++it) {
        const int c = it.key().toInt();
        if (c < 1 || c > AllInputs::MAXJOYS)
            throw McpError("Controllers go from \"1\" to \"4\"");
        if (c > config.sc.nb_controllers)
            throw McpError(QString("This game has %1 controllers. It is the setting nb_controllers, to be changed before the game is launched").arg(config.sc.nb_controllers));
        const QJsonObject o = it.value().toObject();
        checkKeys(o, {"buttons", "axes"});
        auto controller = std::make_unique<ControllerInputs>();
        controller->clear();
        const QJsonArray buttons = o.value("buttons").toArray();
        for (const QJsonValue& v : buttons) {
            const int b = indexOf(BUTTONS, v.toString());
            if (b < 0)
                throw McpError(QString("Unknown controller button \"%1\"").arg(v.toString()));
            controller->buttons |= 1 << b;
        }
        const QJsonObject axes = o.value("axes").toObject();
        for (const QString& name : axes.keys()) {
            const int a = indexOf(AXES, name);
            if (a < 0)
                throw McpError(QString("Unknown controller axis \"%1\"").arg(name));
            controller->axes[a] = intArg(axes, name.toUtf8().constData(), 0, -32768, 32767);
        }
        ai.controllers[c-1] = std::move(controller);
    }

    if (input.value("restart").toBool()) {
        ai.misc.reset(new MiscInputs{});
        ai.misc->flags |= 1 << SingleInput::FLAG_RESTART;
    }
    return ai;
}

/* A line of the movie format. The parser of movies trusts its input, and also
 * reads the format of old versions, so check it before */
static AllInputs lineArg(const QString& text, const Config& config)
{
    static const std::regex format("\\|((E-?\\d{1,9}:\\d{1,9}:-?\\d{1,9}"
        "|K[0-9a-f]{1,8}(:[0-9a-f]{1,8}){0,15}"
        "|M-?\\d{1,9}:-?\\d{1,9}:[AR]:[1.][2.][3.][4.][5.](:-?\\d{1,9})?"
        "|C[1-4](-?\\d{1,5}:){6}[A.][B.][X.][Y.][b.][g.][s.][(.][).][\\[.][\\].][u.][d.][l.][r.]"
        "|F[R1234F]{1,6}|T\\d{1,9}:\\d{1,9}|D\\d{1,9}:\\d{1,9})\\|)*");
    const std::string line = text.trimmed().toStdString();
    AllInputs ai;
    if (line.size() > 2000 || !std::regex_match(line, format) || InputSerialization::readFrame(line, ai) < 0)
        throw McpError(QString("\"%1\" is not a line of a movie").arg(text));
    if (ai.pointer && !config.sc.mouse_support)
        throw McpError("Mouse support is disabled for this game (setting mouse_support)");
    for (int c = config.sc.nb_controllers; c < AllInputs::MAXJOYS; c++) {
        if (ai.controllers[c])
            throw McpError(QString("This game has %1 controllers (setting nb_controllers)").arg(config.sc.nb_controllers));
    }
    return ai;
}

static QJsonObject inputToJson(const AllInputs& ai, const Config& config)
{
    QJsonObject input;
    QJsonArray keys;
    for (uint32_t keysym : ai.keyboard) {
        if (!keysym)
            break;
        const char* name = XKeysymToString(keysym);
        keys.append(name ? QString(name) : hex(keysym));
    }
    if (!keys.isEmpty())
        input["keys"] = keys;

    if (ai.pointer && config.sc.mouse_support) {
        QJsonObject mouse{{"x", ai.pointer->x}, {"y", ai.pointer->y}};
        if (ai.pointer->mode == SingleInput::POINTER_MODE_RELATIVE)
            mouse["relative"] = true;
        if (ai.pointer->wheel)
            mouse["wheel"] = ai.pointer->wheel;
        QJsonArray buttons;
        for (int b = 0; b < 5; b++) {
            if (ai.pointer->mask & (1 << b))
                buttons.append(b + 1);
        }
        if (!buttons.isEmpty())
            mouse["buttons"] = buttons;
        input["mouse"] = mouse;
    }

    QJsonObject controllers;
    for (int c = 0; c < AllInputs::MAXJOYS; c++) {
        if (!ai.controllers[c] || ai.isDefaultController(c))
            continue;
        QJsonObject controller;
        QJsonArray buttons;
        for (size_t b = 0; b < BUTTONS.size(); b++) {
            if (ai.controllers[c]->buttons & (1 << b))
                buttons.append(BUTTONS[b]);
        }
        if (!buttons.isEmpty())
            controller["buttons"] = buttons;
        QJsonObject axes;
        for (size_t a = 0; a < AXES.size(); a++) {
            if (ai.controllers[c]->axes[a])
                axes[AXES[a]] = ai.controllers[c]->axes[a];
        }
        if (!axes.isEmpty())
            controller["axes"] = axes;
        controllers[QString::number(c + 1)] = controller;
    }
    if (!controllers.isEmpty())
        input["controllers"] = controllers;

    if (ai.misc && (ai.misc->flags & (1 << SingleInput::FLAG_RESTART)))
        input["restart"] = true;
    return input;
}

/********** Threads **********/

McpTools::McpTools(Context* c, MainWindow* w, McpServer* s) : context(c), window(w), server(s), scanner("mcp")
{
    /* Lua prints from the game loop thread and from the UI thread */
    QObject::connect(&Lua::Print::get(), &Lua::Print::signalPrint, &ui_object, [this](QString text) {
        std::scoped_lock lock(lua_mutex);
        lua_lines.append(text);
        lua_next++;
        if (lua_lines.size() > MAX_LUA_LINES)
            lua_lines.removeFirst();
    }, Qt::DirectConnection);
}

McpTools::~McpTools()
{
    if (lua_state)
        lua_close(lua_state);
}

void McpTools::reset()
{
    saved_movies.clear();
    searching = false;
}

MovieFile* McpTools::movie()
{
    return &window->gameLoop->movie;
}

/* Run a function at each frame boundary until it returns true */
void McpTools::onGame(std::function<bool()> step)
{
    struct Shared {
        std::exception_ptr exception;
        std::atomic<bool> executing = false;
        std::atomic<Clock::time_point> last;
    };
    auto shared = std::make_shared<Shared>();
    shared->last = Clock::now();

    if (context->status != Context::ACTIVE)
        throw McpError("No game is running. Use launch_game, or ask the user to start one");

    GameTasks& tasks = window->gameLoop->tasks;
    const GameTasks::Handle handle = tasks.post([shared, step] {
        shared->executing = true;
        bool done = true;
        try {
            done = step();
        }
        catch (...) {
            shared->exception = std::current_exception();
        }
        shared->last = Clock::now();
        shared->executing = false;
        return done;
    });

    const Clock::time_point start = Clock::now();
    int progress = 0;
    while (true) {
        const GameTasks::State state = tasks.wait(handle, milliseconds(100));
        if (state == GameTasks::DROPPED)
            throw McpError("The game was closed or restarted. If this lasts, libTAS may be asking the user something, such as to save the movie");
        if (state == GameTasks::DONE)
            break;

        const Clock::time_point now = Clock::now();
        const bool stuck = !shared->executing && (now - shared->last.load() > GAME_TIMEOUT);
        if (call->cancelled || stuck) {
            scanner.is_stopped = true;
            tasks.cancel(handle);
            throw McpError(stuck ? "The game did not reach a new frame in 30 seconds. It may be loading, or stuck" : "Cancelled");
        }

        const int seconds = std::chrono::duration_cast<std::chrono::seconds>(now - start).count();
        if (seconds >= progress + 10) {
            progress = seconds;
            server->sendProgress(*call, seconds);
        }
    }
    if (shared->exception)
        std::rethrow_exception(shared->exception);
}

void McpTools::onGameOnce(std::function<void()> function)
{
    onGame([function] {
        function();
        return true;
    });
}

/* The function must only capture values, because it can be still running when
 * this throws: it is not waited for when the user stops the server from a dialog
 * that it opened */
void McpTools::onUi(std::function<void()> function)
{
    struct Shared {
        std::mutex mutex;
        std::condition_variable changed;
        bool started = false, abandoned = false, done = false;
        std::exception_ptr exception;
    };
    auto shared = std::make_shared<Shared>();

    QTimer::singleShot(0, &ui_object, [shared, function] {
        {
            std::scoped_lock lock(shared->mutex);
            if (shared->abandoned)
                return;
            shared->started = true;
        }
        std::exception_ptr exception;
        try {
            function();
        }
        catch (...) {
            exception = std::current_exception();
        }
        std::scoped_lock lock(shared->mutex);
        shared->exception = exception;
        shared->done = true;
        shared->changed.notify_all();
    });

    const Clock::time_point start = Clock::now();
    std::unique_lock lock(shared->mutex);
    while (!shared->changed.wait_for(lock, milliseconds(100), [&] { return shared->done; })) {
        const bool late = !shared->started && (Clock::now() - start > GAME_TIMEOUT);
        if (call->cancelled || late) {
            shared->abandoned = true;
            throw McpError(late ? "The window of libTAS does not answer" : "Cancelled");
        }
    }
    if (shared->exception)
        std::rethrow_exception(shared->exception);
}

/* The movie belongs to the game loop thread when a game is running, and to the
 * UI thread when not. Only the UI thread leaves the inactive state */
void McpTools::onMovieThread(std::function<void()> function)
{
    if (context->status == Context::INACTIVE) {
        onUi([this, function] {
            if (context->status != Context::INACTIVE)
                throw McpError("A game was just launched. Try again");
            function();
        });
    }
    else {
        onGameOnce(function);
    }
}

/********** Movie **********/

void McpTools::requireMovie()
{
    if (context->config.sc.recording == SharedConfig::NO_RECORDING || movie()->inputs->nbFrames() == 0)
        throw McpError("No movie is open. Launch the game with one");
}

/* The path ends in a shell command, see MovieFile::saveMovie() */
void McpTools::requireSafePath(const QString& path)
{
    if (!QDir::isAbsolutePath(path) || !path.endsWith(".ltm"))
        throw McpError("The path of a movie must be absolute and end with .ltm");
    for (QChar c : path) {
        if (c < QChar(' ') || c == '$' || c == '`' || c == '"' || c == '\\')
            throw McpError("The path of a movie must not contain $, `, \", \\ or control characters");
    }
}

void McpTools::backupMovie()
{
    if (context->config.sc.recording == SharedConfig::NO_RECORDING || movie()->inputs->nbFrames() <= 1)
        return;

    const std::filesystem::path& file = context->config.moviefile;
    if (saved_movies.count(file.string()))
        return;

    std::filesystem::path backup = context->config.tempmoviedir;
    backup /= "mcp_" + file.stem().string() + QDateTime::currentDateTime().toString("_yyyyMMdd-HHmmss").toStdString() + ".ltm";

    int ret = movie()->saveMovie(backup);
    if (ret < 0)
        throw McpError(QString("Nothing was changed, because a copy of the movie could not be saved to %1: %2").arg(backup.c_str(), MovieFile::errorString(ret)));
    saved_movies.insert(file.string());
    last_backup = backup.c_str();
}

void McpTools::requirePlayback()
{
    requireMovie();
    if (context->config.sc.recording == SharedConfig::RECORDING_WRITE)
        throw McpError("The movie is in recording mode. Use set_movie_mode to switch to playback, or give the input to advance");
}

/* Frame argument of an edit, that must not be played yet */
static uint64_t editFrame(const QJsonObject& args, const Context* context, bool active)
{
    const int64_t current = active ? context->framecount : 0;
    const int64_t frame = intArg(args, "frame", current, 0, std::numeric_limits<int>::max());
    if (frame < current)
        throw McpError(QString("Frame %1 was already played, the game is at frame %2. Use seek to go back first").arg(frame).arg(current));
    return frame;
}

/********** Frames **********/

QJsonObject McpTools::frameStatus()
{
    const SharedConfig& sc = context->config.sc;
    QJsonObject o{{"frame", number(context->framecount)}, {"paused", !sc.running},
        {"movie_frames", number(movie()->inputs->nbFrames())}};
    if (context->skipped_draw_frame)
        o["note"] = "The picture of this frame was skipped by fast-forward: a screenshot shows an older one";
    return o;
}

struct McpTools::Condition {
    Address address;
    int type;
    QString compare;
    MemValueType value;
    bool changed = false; // compare to the value at the start

    MemValueType read() const
    {
        return readValue(address.resolve(), type);
    }

    bool met() const
    {
        MemValueType now;
        try {
            now = read();
        }
        catch (const McpError&) {
            /* The pointers may not be set yet */
            return false;
        }
        MemValueType ref = value;
        return withMember(now, type, [&](auto& m) {
            using T = std::decay_t<decltype(m)>;
            T r;
            memcpy(&r, &ref, sizeof(T));
            return compareValues<T>(compare, m, r);
        });
    }
};

/* A run of the game over several frames */
struct McpTools::Move {
    QJsonObject args;
    bool seek = false; // go to frame, else play frames
    int64_t frame = 0, frames = 0;
    std::optional<QJsonObject> condition_args;
    std::optional<QJsonObject> input;
    bool fast = true;
    double seconds = 120;

    bool started = false;
    Clock::time_point deadline;
    uint64_t target = 0, last = 0;
    int64_t loaded_frame = -1;
    std::vector<Read> reads;
    std::optional<Condition> condition;
    QJsonArray samples;
    QString stopped;
    QJsonObject result;
};

static void setRunning(Context* context, GameLoop* loop, bool running, bool fastforward)
{
    context->config.sc.running = running;
    context->config.sc.fastforward = fastforward;
    context->config.sc_modified = true;
    emit loop->sharedConfigChanged();
}

QJsonObject McpTools::move(const std::shared_ptr<Move>& m)
{
    GameLoop* loop = window->gameLoop;
    SharedConfig& sc = context->config.sc;

    auto finish = [=, this, &sc](const char* reason) {
        context->seek_frame = 0;
        loop->forced_inputs.reset();
        if (sc.running || sc.fastforward)
            setRunning(context, loop, false, false);
        m->result = frameStatus();
        m->result["stopped"] = reason;
        if (m->loaded_frame >= 0)
            m->result["loaded_state_of_frame"] = number(m->loaded_frame);
        if (!m->reads.empty())
            m->result["values"] = readAll(m->reads);
        if (!m->samples.isEmpty())
            m->result["samples"] = m->samples;
        return true;
    };

    auto begin = [=, this, &sc]() {
        if (!context->game_window)
            throw McpError("The game has no window yet. Try again later");

        m->reads = readsArg(m->args);
        if (m->condition_args) {
            const QJsonObject& args = *m->condition_args;
            Condition c;
            c.address = addressArg(args);
            c.type = typeArg(args);
            c.compare = args.value("compare").toString();
            if (c.compare == "changed")
                c.value = c.read();
            else if (COMPARES.contains(c.compare))
                c.value = valueArg(args.value("value"), c.type);
            else
                throw McpError("Unknown compare");
            m->condition = c;
        }

        const uint64_t length = movie()->inputs->nbFrames();
        if (m->seek) {
            requireMovie();
            if (static_cast<uint64_t>(m->frame) > length)
                throw McpError(QString("The movie has %1 frames. Use set_input or insert_frames to make it longer").arg(length));
            if (sc.recording == SharedConfig::RECORDING_WRITE) {
                sc.recording = SharedConfig::RECORDING_READ;
                sc.movie_framecount = length;
            }
            m->target = m->frame;
            if (m->target < context->framecount) {
                const int slot = SaveStateList::nearestState(m->target, movie());
                if (slot == -1)
                    throw McpError(QString("There is no savestate before frame %1 on the way to the current frame. Launch the game again, and make savestates with save_state").arg(m->target));
                loadState(slot, false);
                m->loaded_frame = context->framecount;
            }
        }
        else {
            m->target = context->framecount + m->frames;
        }

        if (context->framecount == m->target)
            return finish("target");

        if (sc.recording == SharedConfig::RECORDING_READ) {
            if (m->input)
                throw McpError("The movie is in playback mode. Use set_input, or switch to recording with set_movie_mode");
            if (context->framecount >= length)
                throw McpError(QString("The game is at the end of the movie, which has %1 frames. Use set_input to add frames, or set_movie_mode to record").arg(length));
            m->target = std::min(m->target, length);
        }
        else {
            AllInputs ai = inputArg(m->input.value_or(QJsonObject()), context->config);
            if (context->framecount < length)
                backupMovie();
            loop->forced_inputs = std::make_unique<AllInputs>(ai);
        }

        m->last = context->framecount;
        context->seek_frame = m->target;
        setRunning(context, loop, true, m->fast);
        return false;
    };

    auto step = [=, this, &sc]() {
        if (!m->started) {
            m->started = true;
            m->deadline = Clock::now() + milliseconds(static_cast<int64_t>(m->seconds * 1000));
            return begin();
        }

        if (context->framecount != m->last) {
            m->last = context->framecount;
            if (m->args.value("read_every_frame").toBool() && m->samples.size() < MAX_SAMPLES) {
                QJsonObject sample = readAll(m->reads);
                sample["frame"] = number(context->framecount);
                m->samples.append(sample);
            }
            if (m->condition && m->condition->met())
                return finish("condition");
        }

        if (context->framecount >= m->target) {
            const bool end = (sc.recording == SharedConfig::RECORDING_READ) && !m->seek &&
                (context->framecount >= movie()->inputs->nbFrames());
            return finish(m->condition ? (end ? "end of the movie, condition not met" : "max_frames, condition not met") :
                (end ? "end of the movie" : "target"));
        }
        if (!sc.running)
            return finish("paused by the user or by a marker");
        if (Clock::now() > m->deadline)
            return finish("time limit");
        return false;
    };

    try {
        onGame(step);
    }
    catch (const McpError&) {
        /* The game must not be left running. This does nothing if it closed */
        if (m->started) {
            GameTasks::Handle handle = loop->tasks.post([finish] { return finish("cancelled"); });
            loop->tasks.wait(handle, milliseconds(2000));
        }
        throw;
    }
    return m->result;
}

static void moveArgs(const QJsonObject& args, bool& fast, double& seconds)
{
    fast = args.value("fast_forward").toBool(true);
    seconds = args.value("seconds").toDouble(120);
    if (!(seconds > 0 && seconds <= 3600))
        throw McpError("\"seconds\" must be from 0 to 3600");
}

QJsonObject McpTools::advance(const QJsonObject& args)
{
    auto m = std::make_shared<Move>();
    m->args = args;
    m->frames = intArg(args, "frames", 1, 1, std::numeric_limits<int>::max());
    if (args.contains("input"))
        m->input = args.value("input").toObject();
    moveArgs(args, m->fast, m->seconds);
    return move(m);
}

QJsonObject McpTools::seek(const QJsonObject& args)
{
    auto m = std::make_shared<Move>();
    m->args = args;
    m->seek = true;
    m->frame = intArg(args, "frame", 1, 1, std::numeric_limits<int>::max());
    moveArgs(args, m->fast, m->seconds);
    return move(m);
}

QJsonObject McpTools::advanceUntil(const QJsonObject& args)
{
    auto m = std::make_shared<Move>();
    m->args = args;
    m->condition_args = args;
    m->frames = intArg(args, "max_frames", 3600, 1, std::numeric_limits<int>::max());
    if (args.contains("input"))
        m->input = args.value("input").toObject();
    moveArgs(args, m->fast, m->seconds);
    return move(m);
}

QJsonObject McpTools::setPaused(bool paused)
{
    QJsonObject result;
    onGameOnce([&] {
        if (!paused) {
            if (context->config.sc.recording == SharedConfig::RECORDING_READ && context->framecount >= movie()->inputs->nbFrames())
                throw McpError("The game is at the end of the movie");
            if (context->config.sc.recording == SharedConfig::RECORDING_WRITE && context->framecount < movie()->inputs->nbFrames())
                backupMovie();
        }
        context->seek_frame = 0;
        setRunning(context, window->gameLoop, !paused, false);
        result = frameStatus();
    });
    return result;
}

/********** Program **********/

QJsonObject McpTools::status(const QJsonObject& args)
{
    static const char* const STATUS[] = {"no game running", "starting", "running", "stopping", "restarting"};

    QJsonObject result{{"build", McpProtocol::build()}, {"status", STATUS[context->status]},
        {"changes_allowed", server->changesAllowed()}};
    if (!last_backup.isEmpty())
        result["movie_backup"] = last_backup;
    if (context->status != Context::ACTIVE && context->status != Context::INACTIVE)
        return result;

    onMovieThread([&] {
        const Config& config = context->config;
        const SharedConfig& sc = config.sc;
        const bool active = (context->status == Context::ACTIVE);

        result["game"] = context->gamepath.c_str();
        result["game_arguments"] = config.gameargs.c_str();
        result["movie"] = config.moviefile.c_str();
        result["movie_mode"] = (sc.recording == SharedConfig::RECORDING_WRITE) ? "recording" :
            (sc.recording == SharedConfig::RECORDING_READ) ? "playback" : "none";
        result["movie_frames"] = number(movie()->inputs->nbFrames());
        result["movie_unsaved"] = active ? movie()->inputs->modifiedSinceLastSave : movie()->inputs->modifiedWhileInactive;
        result["mouse_support"] = sc.mouse_support;
        result["controllers"] = sc.nb_controllers;
        if (!active)
            return;

        const QJsonObject frame = frameStatus();
        for (auto it = frame.begin(); it != frame.end(); ++it)
            result[it.key()] = it.value();
        result["framerate"] = QString("%1/%2").arg(context->current_framerate_num).arg(context->current_framerate_den);
        result["game_time"] = context->current_time_sec + context->current_time_nsec / 1e9;
        result["rerecords"] = static_cast<double>(context->rerecord_count);
        result["draw_frame"] = context->draw_frame;
        result["has_window"] = (context->game_window != 0);
        result["address_size"] = MemAccess::getAddrSize();
        result["encoding"] = sc.av_dumping;
        if (first_write_frame >= 0)
            result["memory_written_at_frame"] = number(first_write_frame);
        const std::vector<Read> reads = readsArg(args);
        if (!reads.empty())
            result["values"] = readAll(reads);
    });
    return result;
}

QJsonObject McpTools::launchGame(const QJsonObject& args)
{
    MainWindow::AgentLaunch launch;
    launch.gamepath = args.value("game").toString();
    if (!launch.gamepath.isEmpty() && !QDir::isAbsolutePath(launch.gamepath))
        throw McpError("The path of the game must be absolute");
    launch.set_args = args.contains("arguments");
    launch.args = args.value("arguments").toString();
    launch.moviepath = args.value("movie").toString();
    if (!launch.moviepath.isEmpty())
        requireSafePath(launch.moviepath);

    const QString mode = args.value("mode").toString();
    if (mode == "playback")
        launch.recording = SharedConfig::RECORDING_READ;
    else if (mode == "recording")
        launch.recording = SharedConfig::RECORDING_WRITE;
    else if (mode == "none")
        launch.recording = SharedConfig::NO_RECORDING;
    else if (!mode.isEmpty())
        throw McpError("Unknown mode");
    if (launch.recording == SharedConfig::NO_RECORDING && !launch.moviepath.isEmpty())
        throw McpError("A movie needs the mode playback or recording");

    launch.overwrite = args.value("overwrite").toBool();
    launch.discard_unsaved = args.value("discard_unsaved").toBool();
    launch.paused = args.value("paused").toBool(true);

    const QJsonObject settings = args.value("settings").toObject();
    for (auto it = settings.begin(); it != settings.end(); ++it)
        launch.settings.emplace_back(it.key().toStdString(), it.value().toVariant().toString().toStdString());

    auto error = std::make_shared<QString>();
    MainWindow* w = window;
    onUi([w, launch, error] { *error = w->launchForAgent(launch); });
    if (!error->isEmpty())
        throw McpError(*error);

    first_write_frame = -1;
    saved_movies.clear();
    searching = false;

    /* Wait for the first frame with a window */
    const Clock::time_point start = Clock::now();
    int progress = 0;
    while (true) {
        std::this_thread::sleep_for(milliseconds(100));
        if (call->cancelled)
            throw McpError("Cancelled");
        if (context->status == Context::INACTIVE)
            throw McpError("The game closed at startup. The terminal where libTAS runs may tell why");
        if (context->status == Context::ACTIVE && context->game_window)
            break;
        const int seconds = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - start).count();
        if (seconds >= 120)
            throw McpError("The game was launched, but has no window after 120 seconds. Use status to see if it gets one, or stop_game");
        if (seconds >= progress + 10) {
            progress = seconds;
            server->sendProgress(*call, seconds);
        }
    }
    return status(QJsonObject());
}

QJsonObject McpTools::stopGame(const QJsonObject& args)
{
    const bool discard = args.value("discard_unsaved").toBool();
    const bool force = args.value("force").toBool();

    if (context->status == Context::INACTIVE)
        throw McpError("No game is running");

    if (context->status == Context::ACTIVE) {
        try {
            onGameOnce([&] {
                MovieFileInputs* inputs = movie()->inputs;
                if (context->config.sc.recording != SharedConfig::NO_RECORDING && inputs->modifiedSinceLastSave) {
                    if (!discard)
                        throw McpError("The movie has unsaved changes. Use save_movie, or pass discard_unsaved");
                    /* Still keep a copy of what is thrown away */
                    saved_movies.clear();
                    backupMovie();
                    inputs->modifiedSinceLastSave = false;
                }
                /* No frame must be recorded until the game is stopped */
                setRunning(context, window->gameLoop, false, false);
            });
        }
        catch (const McpError&) {
            /* The game may not answer. The user is then asked about the movie */
            if (!force || call->cancelled)
                throw;
        }
    }

    MainWindow* w = window;
    onUi([w] { w->stopForAgent(); });

    const Clock::time_point start = Clock::now();
    bool killed = false;
    while (context->status != Context::INACTIVE) {
        std::this_thread::sleep_for(milliseconds(100));
        if (call->cancelled)
            throw McpError("Cancelled");
        const auto elapsed = Clock::now() - start;
        if (force && !killed && elapsed > std::chrono::seconds(5)) {
            killed = true;
            onUi([w] { w->stopForAgent(); });
        }
        if (elapsed > std::chrono::seconds(20))
            throw McpError("The game did not stop. Pass force to kill it, or look at the libTAS window, which may ask the user something");
    }

    QJsonObject result{{"stopped", true}};
    if (!last_backup.isEmpty())
        result["movie_backup"] = last_backup;
    return result;
}

/* The game writes the picture when it reads the message, so a request that is
 * answered tells when it is done */
QJsonObject McpTools::screenshot(const QJsonObject& args, QByteArray& png)
{
    QTemporaryDir dir;
    if (!dir.isValid())
        throw McpError("Could not create a temporary directory");
    const QString path = dir.filePath("screenshot.png");

    QJsonObject result;
    onGameOnce([&] {
        if (!context->game_window)
            throw McpError("The game has no window yet");
        sendMessage(MSGN_SCREENSHOT);
        sendString(path.toStdString());
        MouseInputs mi;
        mi.clear();
        sendMessage(MSGN_SCALE_POINTER_INPUTS);
        sendData(&mi, sizeof(MouseInputs));
        receiveData(&mi, sizeof(MouseInputs));
        result = frameStatus();
    });

    QImage image(path);
    if (image.isNull())
        throw McpError("The game gave no picture. Screenshots need the ffmpeg program, and a frame that was drawn");

    const QJsonArray region = args.value("region").toArray();
    if (!region.isEmpty()) {
        const QRect rect = QRect(region.at(0).toInt(), region.at(1).toInt(), region.at(2).toInt(), region.at(3).toInt()) & image.rect();
        if (region.size() != 4 || rect.isEmpty())
            throw McpError(QString("The region must be x, y, width, height inside of the picture, which is %1x%2").arg(image.width()).arg(image.height()));
        image = image.copy(rect);
    }
    result["width"] = image.width();
    result["height"] = image.height();

    const int max_width = intArg(args, "max_width", 640, 16, 8192);
    if (image.width() > max_width) {
        image = image.scaledToWidth(max_width, Qt::SmoothTransformation);
        result["scaled_to"] = QString("%1x%2").arg(image.width()).arg(image.height());
    }

    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return result;
}

/********** Movie tools **********/

QJsonObject McpTools::getInput(const QJsonObject& args)
{
    QJsonObject result;
    onMovieThread([&] {
        const int64_t length = movie()->inputs->nbFrames();
        const int64_t frame = intArg(args, "frame", (context->status == Context::ACTIVE) ? context->framecount : 0, 0, std::numeric_limits<int>::max());
        const int64_t count = intArg(args, "count", 60, 1, 10000);

        QJsonArray groups;
        std::string last_line;
        QJsonObject group;
        int repeat = 0;
        auto flush = [&] {
            if (!repeat)
                return;
            group["count"] = repeat;
            groups.append(group);
        };
        for (int64_t f = frame; f < std::min(frame + count, length); f++) {
            const AllInputs& ai = movie()->inputs->getInputs(f);
            std::ostringstream stream;
            InputSerialization::writeFrame(stream, ai);
            std::string line = stream.str();
            line.erase(line.find_last_not_of('\n') + 1);
            if (repeat && line == last_line) {
                repeat++;
                continue;
            }
            flush();
            last_line = line;
            repeat = 1;
            group = QJsonObject{{"frame", number(f)}, {"input", inputToJson(ai, context->config)}};
            /* What cannot be written as an input */
            if (line.find("|E") != std::string::npos || line.find("|T") != std::string::npos || line.find("|D") != std::string::npos ||
                (ai.misc && (ai.misc->flags & ~(1u << SingleInput::FLAG_RESTART))))
                group["line"] = line.c_str();
        }
        flush();
        result = QJsonObject{{"movie_frames", number(length)}, {"inputs", groups}};
        if (context->status == Context::ACTIVE)
            result["frame"] = number(context->framecount);
    });
    return result;
}

QJsonObject McpTools::setInput(const QJsonObject& args)
{
    QJsonObject result;
    onMovieThread([&] {
        requirePlayback();
        const uint64_t frame = editFrame(args, context, context->status == Context::ACTIVE);

        std::vector<AllInputs> inputs;
        const QJsonArray groups = args.value("inputs").toArray();
        for (const QJsonValue& v : groups) {
            const QJsonObject group = v.toObject();
            checkKeys(group, {"count", "input", "line"});
            if (group.contains("input") == group.contains("line"))
                throw McpError("Each group needs either an input or a line");
            const AllInputs ai = group.contains("line") ? lineArg(group.value("line").toString(), context->config) :
                inputArg(group.value("input").toObject(), context->config);
            const int64_t count = intArg(group, "count", 1, 1, 1000000);
            if (inputs.size() + count > 1000000)
                throw McpError("Too many frames");
            inputs.insert(inputs.end(), count, ai);
        }
        if (inputs.empty())
            throw McpError("There are no inputs");

        MovieFileInputs* mi = movie()->inputs;
        const uint64_t length = mi->nbFrames();
        if (frame > length + 1000000)
            throw McpError(QString("The frame is too far after the end of the movie, which has %1 frames").arg(length));

        if (args.value("merge").toBool()) {
            for (size_t i = 0; i < inputs.size() && frame + i < length; i++) {
                AllInputs merged = mi->getInputs(frame + i);
                if (!merged.events.empty() || !inputs[i].events.empty())
                    throw McpError("Frames with events cannot be merged");
                std::set<SingleInput> set;
                inputs[i].extractInputs(set);
                for (const SingleInput& si : set)
                    merged.setInput(si, inputs[i].getInput(si));
                inputs[i] = merged;
            }
        }

        backupMovie();

        /* An edit stays inside of the movie, the rest is added after it */
        int steps = 0;
        const uint64_t inside = (frame < length) ? std::min<uint64_t>(inputs.size(), length - frame) : 0;
        if (inside) {
            mi->editInputs(std::vector<AllInputs>(inputs.begin(), inputs.begin() + inside), frame);
            steps++;
        }
        if (inside < inputs.size()) {
            std::vector<AllInputs> added;
            if (frame > length) {
                AllInputs blank;
                blank.clear();
                added.assign(frame - length, blank);
            }
            added.insert(added.end(), inputs.begin() + inside, inputs.end());
            mi->insertInputsBefore(added, length);
            steps++;
        }
        mi->processPendingActions();

        result = QJsonObject{{"frame", number(frame)}, {"count", number(static_cast<uint64_t>(inputs.size()))},
            {"movie_frames", number(mi->nbFrames())}, {"undo_steps", steps}};
    });
    return result;
}

QJsonObject McpTools::insertFrames(const QJsonObject& args)
{
    QJsonObject result;
    onMovieThread([&] {
        requirePlayback();
        const uint64_t frame = editFrame(args, context, context->status == Context::ACTIVE);
        const int count = intArg(args, "count", 1, 1, 1000000);
        if (frame > movie()->inputs->nbFrames())
            throw McpError(QString("The movie has %1 frames").arg(movie()->inputs->nbFrames()));
        backupMovie();
        movie()->inputs->insertInputsBefore(frame, count);
        movie()->inputs->processPendingActions();
        result = QJsonObject{{"movie_frames", number(movie()->inputs->nbFrames())}};
    });
    return result;
}

QJsonObject McpTools::deleteFrames(const QJsonObject& args)
{
    QJsonObject result;
    onMovieThread([&] {
        requirePlayback();
        const uint64_t frame = editFrame(args, context, context->status == Context::ACTIVE);
        const int count = intArg(args, "count", 1, 1, std::numeric_limits<int>::max());
        const uint64_t length = movie()->inputs->nbFrames();
        if (frame + count > length)
            throw McpError(QString("The movie has %1 frames").arg(length));
        if (static_cast<uint64_t>(count) == length)
            throw McpError("All the frames of a movie cannot be deleted");
        backupMovie();
        movie()->inputs->deleteInputs(frame, count);
        movie()->inputs->processPendingActions();
        result = QJsonObject{{"movie_frames", number(movie()->inputs->nbFrames())}};
    });
    return result;
}

QJsonObject McpTools::undo(bool redo)
{
    QJsonObject result;
    onMovieThread([&] {
        requirePlayback();
        MovieFileChangeLog* log = movie()->changelog;
        if (redo ? !log->canRedo() : !log->canUndo())
            throw McpError(redo ? "There is nothing to redo" : "There is nothing to undo");
        const QString text = redo ? log->redoText() : log->undoText();
        backupMovie();
        if (!(redo ? log->redo() : log->undo()))
            throw McpError(QString("\"%1\" is about frames that were already played. Use seek to go back first").arg(text));
        result = QJsonObject{{redo ? "redone" : "undone", text}, {"movie_frames", number(movie()->inputs->nbFrames())}};
    });
    return result;
}

QJsonObject McpTools::setMovieMode(const QJsonObject& args)
{
    const QString mode = args.value("mode").toString();
    if (mode != "playback" && mode != "recording")
        throw McpError("Unknown mode");

    QJsonObject result;
    onGameOnce([&] {
        requireMovie();
        SharedConfig& sc = context->config.sc;
        const uint64_t length = movie()->inputs->nbFrames();
        if (mode == "recording" && context->framecount > length)
            throw McpError("Cannot record after the end of the movie");
        sc.recording = (mode == "recording") ? SharedConfig::RECORDING_WRITE : SharedConfig::RECORDING_READ;
        sc.movie_framecount = length;
        context->config.sc_modified = true;
        emit window->gameLoop->sharedConfigChanged();
        result = frameStatus();
        result["movie_mode"] = mode;
    });
    return result;
}

QJsonObject McpTools::saveMovie(const QJsonObject& args)
{
    const QString path = args.value("path").toString();
    if (!path.isEmpty())
        requireSafePath(path);

    QJsonObject result;
    onMovieThread([&] {
        requireMovie();
        const std::filesystem::path file = path.isEmpty() ? context->config.moviefile : std::filesystem::path(path.toStdString());
        const bool own = (file == context->config.moviefile);
        if (own)
            requireSafePath(file.c_str());
        else if (std::filesystem::exists(file) && !args.value("overwrite").toBool())
            throw McpError("The file exists. Pass overwrite to replace it");

        const int ret = own ? movie()->saveMovie() : movie()->saveMovie(file);
        if (ret < 0) {
            if (own)
                movie()->inputs->modifiedSinceLastSave = true;
            throw McpError(QString("Could not save the movie: %1").arg(MovieFile::errorString(ret)));
        }
        if (own)
            movie()->inputs->modifiedWhileInactive = false;
        result = QJsonObject{{"saved", file.c_str()}, {"movie_frames", number(movie()->inputs->nbFrames())}};
    });
    return result;
}

QJsonObject McpTools::listStates()
{
    QJsonArray states;
    onGameOnce([&] {
        for (int slot = 1; slot <= 10; slot++) {
            const SaveState& state = SaveStateList::get(slot);
            if (!state.framecount)
                continue;
            QJsonObject o{{"slot", slot}, {"frame", number(state.framecount)}};
            if (state.parent > 0)
                o["parent_slot"] = state.parent;
            states.append(o);
        }
    });
    return QJsonObject{{"states", states}};
}

QJsonObject McpTools::saveStateTool(const QJsonObject& args)
{
    QJsonObject result;
    onGameOnce([&] {
        if (!context->game_window)
            throw McpError("The game has no window yet");
        if (context->config.sc.av_dumping)
            throw McpError("Savestates are not allowed during a video encode");

        int slot = intArg(args, "slot", 0, 1, 10);
        for (int s = 1; !slot && s <= 10; s++) {
            if (!SaveStateList::get(s).framecount)
                slot = s;
        }
        if (!slot)
            throw McpError("All slots are used. Pass a slot and overwrite");
        const uint64_t old = SaveStateList::get(slot).framecount;
        if (old && !args.value("overwrite").toBool())
            throw McpError(QString("Slot %1 has a state of frame %2. Pass overwrite to replace it").arg(slot).arg(old));

        if (SaveStateList::save(slot, context, *movie()) != MSGB_SAVING_SUCCEEDED)
            throw McpError("The game could not save its state");
        emit window->gameLoop->gameEvents->savestatePerformed(slot, context->framecount);
        result = QJsonObject{{"slot", slot}, {"frame", number(context->framecount)}};
    });
    return result;
}

/* Same as the hotkeys in GameEvents::processEvent(), without the dialogs */
void McpTools::loadState(int slot, bool branch)
{
    SharedConfig& sc = context->config.sc;
    if (sc.av_dumping)
        throw McpError("Savestates are not allowed during a video encode");
    if (!SaveStateList::get(slot).framecount)
        throw McpError(QString("There is no state in slot %1").arg(slot));

    /* The movie gets replaced by the one of the state */
    if (branch || sc.recording == SharedConfig::RECORDING_WRITE)
        backupMovie();

    bool editor = false;
    emit window->gameLoop->gameEvents->isInputEditorVisible(editor);

    const int error = SaveStateList::load(slot, context, *movie(), branch, editor);
    if (error == SaveState::EINPUTMISMATCH)
        throw McpError(QString("The inputs before the state of slot %1 are not the ones of the movie anymore. Pass branch to load_state to bring its movie back").arg(slot));
    if (error < 0)
        throw McpError(QString("There is no state to load in slot %1").arg(slot));

    if (SaveStateList::postLoad(slot, context, *movie(), branch, editor) != MSGB_LOADING_SUCCEEDED)
        throw McpError("The game could not load the state. The setting opengl_soft makes savestates more stable");

    context->skipped_draw_frame = false;
    if (first_write_frame > static_cast<int64_t>(context->framecount))
        first_write_frame = -1;
    if (sc.recording == SharedConfig::RECORDING_READ)
        sc.movie_framecount = movie()->inputs->nbFrames();
    emit window->gameLoop->gameEvents->savestatePerformed(slot, 0);
}

QJsonObject McpTools::loadStateTool(const QJsonObject& args)
{
    QJsonObject result;
    onGameOnce([&] {
        if (!context->game_window)
            throw McpError("The game has no window yet");
        loadState(intArg(args, "slot", 0, 1, 10), args.value("branch").toBool());
        context->seek_frame = 0;
        setRunning(context, window->gameLoop, false, false);
        result = frameStatus();
    });
    return result;
}

QJsonObject McpTools::listMarkers()
{
    /* The input editor changes the markers from the UI thread */
    auto markers = std::make_shared<QJsonArray>();
    MovieFile* m = movie();
    onUi([m, markers] {
        for (const auto& [frame, text] : m->editor->markers)
            markers->append(QJsonObject{{"frame", frame}, {"text", text.c_str()}});
    });
    return QJsonObject{{"markers", *markers}};
}

QJsonObject McpTools::setMarker(const QJsonObject& args)
{
    onMovieThread([&] {
        requireMovie();
        const int frame = intArg(args, "frame", context->framecount, 0, std::numeric_limits<int>::max());
        backupMovie();
        emit window->gameLoop->setMarker(frame, args.value("text").toString());
    });
    return QJsonObject{{"set", true}};
}

/********** Memory tools **********/

QJsonObject McpTools::listMemory(const QJsonObject& args)
{
    const bool sections = args.value("sections").toBool();
    const QString filter = args.value("filter").toString();

    QJsonArray list;
    bool truncated = false;
    onGameOnce([&] {
        MemLayout layout;
        MemSection section;
        std::set<std::string> files;
        while (layout.nextSection(MemSection::MemAll, 0, section)) {
            const std::string file = std::filesystem::path(section.filename).filename();
            if (!filter.isEmpty() && !QString::fromStdString(section.filename).contains(filter, Qt::CaseInsensitive))
                continue;
            if (!sections && (file.empty() || !files.insert(file).second))
                continue;
            if (list.size() >= 1000) {
                truncated = true;
                break;
            }
            QJsonObject o{{"address", hex(section.addr)}};
            if (!file.empty())
                o["file"] = file.c_str();
            if (sections) {
                o["size"] = static_cast<double>(section.size);
                o["access"] = QString(section.readflag ? "r" : "-") + (section.writeflag ? "w" : "-") + (section.execflag ? "x" : "-");
            }
            else {
                o["path"] = section.filename.c_str();
            }
            list.append(o);
        }
    });
    QJsonObject result{{sections ? "sections" : "files", list}};
    if (truncated)
        result["note"] = "There are more, use filter";
    return result;
}

QJsonObject McpTools::readMemory(const QJsonObject& args)
{
    const QString type_name = args.value("type").toString();
    QJsonObject result;
    onGameOnce([&] {
        const uintptr_t addr = addressArg(args).resolve();
        result["address"] = hex(addr);
        result["frame"] = number(context->framecount);

        if (type_name == "bytes" || type_name == "string") {
            QByteArray data(intArg(args, "count", (type_name == "bytes") ? 64 : 256, 1, 65536), 0);
            /* A text can be close to the end of a section, so only read up to
             * the end of the page if it all fails */
            size_t read = MemAccess::read(data.data(), reinterpret_cast<void*>(addr), data.size());
            if (read != static_cast<size_t>(data.size())) {
                data.resize(std::min<size_t>(data.size(), 4096 - (addr & 4095)));
                read = MemAccess::read(data.data(), reinterpret_cast<void*>(addr), data.size());
                if (read != static_cast<size_t>(data.size()))
                    throw McpError(QString("Could not read the memory at %1").arg(hex(addr)));
            }
            if (type_name == "string")
                result["text"] = QString::fromUtf8(data.constData(), strnlen(data.constData(), data.size()));
            else {
                QString bytes = QString::fromLatin1(data.toHex());
                for (int i = bytes.size() - 2; i > 0; i -= 2)
                    bytes.insert(i, ' ');
                result["bytes"] = bytes;
            }
            result["size"] = static_cast<double>(data.size());
            return;
        }

        const int type = typeArg(args);
        const int size = MemValue::type_size(type);
        const int count = intArg(args, "count", 1, 1, 65536 / size);
        QJsonArray values;
        for (int i = 0; i < count; i++)
            values.append(valueToJson(readValue(addr + i*size, type), type));
        if (count == 1)
            result["value"] = values.first();
        else
            result["values"] = values;
    });
    return result;
}

QJsonObject McpTools::writeMemory(const QJsonObject& args)
{
    QJsonObject result;
    onGameOnce([&] {
        const uintptr_t addr = addressArg(args).resolve();
        const int type = typeArg(args);
        MemValueType value = valueArg(args.value("value"), type);
        const MemValueType old = readValue(addr, type);
        const size_t size = MemValue::type_size(type);
        if (MemAccess::write(&value, reinterpret_cast<void*>(addr), size) != size)
            throw McpError(QString("Could not write the memory at %1").arg(hex(addr)));
        if (first_write_frame < 0)
            first_write_frame = context->framecount;
        result = QJsonObject{{"address", hex(addr)}, {"previous_value", valueToJson(old, type)}, {"value", valueToJson(value, type)}};
    });
    return result;
}

static CompareOperator operatorArg(const QJsonObject& args)
{
    static const CompareOperator OPERATORS[] = {CompareOperator::Equal, CompareOperator::NotEqual, CompareOperator::Less,
        CompareOperator::Greater, CompareOperator::LessEqual, CompareOperator::GreaterEqual};
    const int i = COMPARES.indexOf(args.value("compare").toString());
    if (i < 0)
        throw McpError("\"compare\" must be one of " + COMPARES.join(", "));
    return OPERATORS[i];
}

QJsonObject McpTools::searchStart(const QJsonObject& args)
{
    onGameOnce([&] {
        const int type = typeArg(args);
        MemValueType value = {};
        CompareType compare = CompareType::Previous;
        CompareOperator op = CompareOperator::Equal;
        if (args.contains("compare")) {
            op = operatorArg(args);
            if (!args.contains("value"))
                throw McpError("The first search compares to a value, or to nothing");
            value = valueArg(args.value("value"), type);
            compare = CompareType::Value;
        }
        const uintptr_t begin = args.contains("begin") ? addressValue(args.value("begin")) : 0;
        const uintptr_t end = args.contains("end") ? addressValue(args.value("end")) : 0x7ffffffff000;
        const int flags = MemSection::MemNoSpecial | MemSection::MemNoRO | MemSection::MemNoExec;

        searching = false;
        const int error = scanner.first_scan(flags, type, args.value("unaligned").toBool() ? 1 : 0, compare, op, value, MemValueType{}, begin, end);
        if (error < 0)
            throw McpError("The search failed or was stopped. There may be no space left in the RAM search directory");
        searching = true;
    });
    return searchResults(QJsonObject{{"limit", 20}});
}

QJsonObject McpTools::searchFilter(const QJsonObject& args)
{
    onGameOnce([&] {
        if (!searching)
            throw McpError("There is no search. Use search_start");
        if (!scanner.scan_count())
            throw McpError("The search has no result left. Use search_start");

        MemValueType value = {}, difference = {};
        CompareType compare = CompareType::Previous;
        CompareOperator op;
        if (args.contains("difference")) {
            if (args.contains("compare") || args.contains("value"))
                throw McpError("Pass either difference or compare");
            op = CompareOperator::Different;
            difference = valueArg(args.value("difference"), scanner.value_type);
        }
        else {
            op = operatorArg(args);
            if (args.contains("value")) {
                compare = CompareType::Value;
                value = valueArg(args.value("value"), scanner.value_type);
            }
        }
        if (scanner.scan(false, compare, op, value, difference) < 0) {
            searching = false;
            throw McpError("The search failed or was stopped, and its results are lost. Use search_start");
        }
    });
    return searchResults(QJsonObject{{"limit", 20}});
}

QJsonObject McpTools::searchResults(const QJsonObject& args)
{
    QJsonObject result;
    onGameOnce([&] {
        if (!searching)
            throw McpError("There is no search. Use search_start");
        const int64_t shown = scanner.scan_count() ? scanner.display_scan_count() : 0;
        const int64_t offset = intArg(args, "offset", 0, 0, std::numeric_limits<int>::max());
        const int64_t limit = intArg(args, "limit", 50, 1, 1000);

        result["count"] = number(scanner.scan_count());
        if (scanner.scan_count() && !shown) {
            result["note"] = "Too many results to list, use search_filter";
            return;
        }

        /* Addresses inside of a file stay the same in the next run */
        std::vector<MemSection> sections;
        MemLayout layout;
        MemSection section;
        std::map<std::string, uintptr_t> bases;
        while (layout.nextSection(MemSection::MemAll, 0, section)) {
            sections.push_back(section);
            bases.emplace(std::filesystem::path(section.filename).filename(), section.addr);
        }

        QJsonArray list;
        for (int64_t i = offset; i < std::min(offset + limit, shown); i++) {
            const uintptr_t addr = scanner.get_address(i);
            MemValueType previous = {};
            memcpy(&previous, scanner.get_previous_value(i), scanner.value_type_size);
            QJsonObject o{{"address", hex(addr)}, {"previous", valueToJson(previous, scanner.value_type)},
                {"value", valueToJson(scanner.get_current_value(i), scanner.value_type)}};
            for (const MemSection& s : sections) {
                if (addr < s.addr || addr >= s.endaddr)
                    continue;
                const std::string file = std::filesystem::path(s.filename).filename();
                if (!file.empty() && file[0] != '[')
                    o["file"] = QString("%1+%2").arg(file.c_str(), hex(addr - bases[file]));
            }
            list.append(o);
        }
        result["results"] = list;
    });
    return result;
}

/********** Lua tools **********/

/* Called with the lock */
QJsonArray McpTools::luaLines(int64_t since)
{
    QJsonArray lines;
    const int64_t first = lua_next - lua_lines.size();
    for (int64_t i = std::max(since, first); i < lua_next; i++)
        lines.append(lua_lines.at(i - first));
    return lines;
}

/* Only used by the game loop thread */
static Clock::time_point lua_deadline;
static const std::atomic<bool>* lua_cancelled;

static void luaLimit(lua_State* L, lua_Debug*)
{
    if (Clock::now() > lua_deadline || *lua_cancelled)
        luaL_error(L, "stopped by the time limit");
}

QJsonObject McpTools::runLua(const QJsonObject& args)
{
    const QByteArray code = args.value("code").toString().toUtf8();
    const double seconds = args.value("seconds").toDouble(10);
    if (!(seconds > 0 && seconds <= 60))
        throw McpError("\"seconds\" must be from 0 to 60");

    QJsonObject result;
    onGameOnce([&] {
        backupMovie();

        if (!lua_state) {
            lua_state = Lua::Main::new_state();
            /* A callback would need this state to stay as it is, and the others
             * only work inside of callbacks */
            for (const char* name : {"callback", "gui", "input"}) {
                lua_pushnil(lua_state);
                lua_setglobal(lua_state, name);
            }
        }
        lua_State* L = lua_state;
        lua_settop(L, 0);

        int64_t first;
        {
            std::scoped_lock lock(lua_mutex);
            first = lua_next;
        }

        /* Accept an expression, like the interpreter of Lua */
        const QByteArray expression = "return " + code;
        int ret = luaL_loadbufferx(L, expression.constData(), expression.size(), "=code", "t");
        if (ret != LUA_OK) {
            lua_settop(L, 0);
            ret = luaL_loadbufferx(L, code.constData(), code.size(), "=code", "t");
        }

        if (ret == LUA_OK) {
            lua_deadline = Clock::now() + milliseconds(static_cast<int64_t>(seconds * 1000));
            lua_cancelled = &call->cancelled;
            lua_sethook(L, luaLimit, LUA_MASKCOUNT, 10000);
            ret = lua_pcall(L, 0, LUA_MULTRET, 0);
            lua_sethook(L, nullptr, 0, 0);
        }
        movie()->inputs->processPendingActions();

        QJsonArray values;
        for (int i = 1; i <= lua_gettop(L); i++) {
            const char* text = lua_isstring(L, i) ? lua_tostring(L, i) : nullptr;
            if (text)
                values.append(text);
            else if (lua_isnil(L, i))
                values.append(QJsonValue::Null);
            else if (lua_isboolean(L, i))
                values.append(static_cast<bool>(lua_toboolean(L, i)));
            else
                values.append(QString("(%1)").arg(luaL_typename(L, i)));
        }
        lua_settop(L, 0);

        std::scoped_lock lock(lua_mutex);
        if (ret != LUA_OK)
            result["error"] = values.isEmpty() ? QJsonValue("unknown error") : values.first();
        else
            result["returned"] = values;
        result["printed"] = luaLines(first);
    });
    return result;
}

QJsonObject McpTools::luaScripts(const QJsonObject& args)
{
    const QString action = args.value("action").toString();
    const QString path = args.value("path").toString();
    if (action != "list" && action != "add" && action != "remove")
        throw McpError("Unknown action");
    if (action != "list" && (!QDir::isAbsolutePath(path) || !QFileInfo(path).isFile()) && action == "add")
        throw McpError("The path must be the absolute path of a file");

    if (action == "add" && context->status == Context::ACTIVE)
        onGameOnce([&] { backupMovie(); });

    int64_t first;
    {
        std::scoped_lock lock(lua_mutex);
        first = lua_next;
    }

    auto files = std::make_shared<QJsonArray>();
    MainWindow* w = window;
    onUi([w, action, path, files] {
        std::vector<Lua::LuaFunctionList::LuaFile>& list = Lua::Callbacks::getList().fileList;
        if (action == "add") {
            w->addLuaScript(path);
        }
        else if (action == "remove") {
            int row = -1;
            for (size_t i = 0; i < list.size(); i++) {
                if (list[i].file == path.toStdString())
                    row = i;
            }
            if (row < 0)
                throw McpError("This script is not in the list");
            w->removeLuaScript(row);
        }
        for (const auto& file : list)
            files->append(QJsonObject{{"path", file.file.c_str()}, {"enabled", file.enabled}});
    });

    std::scoped_lock lock(lua_mutex);
    return QJsonObject{{"scripts", *files}, {"printed", luaLines(first)}};
}

QJsonObject McpTools::luaConsole(const QJsonObject& args)
{
    const int64_t since = intArg(args, "since", 0, 0, 1LL << 53);
    std::scoped_lock lock(lua_mutex);
    return QJsonObject{{"lines", luaLines(since)}, {"next", number(lua_next)}};
}

/********** Dispatch **********/

QJsonObject McpTools::run(McpCall& c)
{
    using Function = std::function<QJsonObject(const QJsonObject&)>;
    using A = const QJsonObject&;

    call = &c;
    QByteArray png;
    const std::map<QString, Function> functions = {
        {"status", [this](A a) { return status(a); }},
        {"launch_game", [this](A a) { return launchGame(a); }},
        {"stop_game", [this](A a) { return stopGame(a); }},
        {"pause", [this](A) { return setPaused(true); }},
        {"resume", [this](A) { return setPaused(false); }},
        {"advance", [this](A a) { return advance(a); }},
        {"seek", [this](A a) { return seek(a); }},
        {"advance_until", [this](A a) { return advanceUntil(a); }},
        {"screenshot", [this, &png](A a) { return screenshot(a, png); }},
        {"get_input", [this](A a) { return getInput(a); }},
        {"set_input", [this](A a) { return setInput(a); }},
        {"insert_frames", [this](A a) { return insertFrames(a); }},
        {"delete_frames", [this](A a) { return deleteFrames(a); }},
        {"undo", [this](A) { return undo(false); }},
        {"redo", [this](A) { return undo(true); }},
        {"set_movie_mode", [this](A a) { return setMovieMode(a); }},
        {"save_movie", [this](A a) { return saveMovie(a); }},
        {"list_states", [this](A) { return listStates(); }},
        {"save_state", [this](A a) { return saveStateTool(a); }},
        {"load_state", [this](A a) { return loadStateTool(a); }},
        {"list_markers", [this](A) { return listMarkers(); }},
        {"set_marker", [this](A a) { return setMarker(a); }},
        {"list_memory", [this](A a) { return listMemory(a); }},
        {"read_memory", [this](A a) { return readMemory(a); }},
        {"write_memory", [this](A a) { return writeMemory(a); }},
        {"search_start", [this](A a) { return searchStart(a); }},
        {"search_filter", [this](A a) { return searchFilter(a); }},
        {"search_results", [this](A a) { return searchResults(a); }},
        {"run_lua", [this](A a) { return runLua(a); }},
        {"lua_scripts", [this](A a) { return luaScripts(a); }},
        {"lua_console", [this](A a) { return luaConsole(a); }},
    };

    const QJsonObject result = functions.at(c.tool)(c.arguments);

    QJsonArray content;
    if (!png.isEmpty())
        content.append(QJsonObject{{"type", "image"}, {"mimeType", "image/png"}, {"data", QString::fromLatin1(png.toBase64())}});
    content.append(QJsonObject{{"type", "text"}, {"text", QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact))}});
    return QJsonObject{{"content", content}};
}
