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

#ifndef LIBTAS_MCPTOOLS_H_INCLUDED
#define LIBTAS_MCPTOOLS_H_INCLUDED

#include "ramsearch/MemScanner.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>

struct Context;
struct McpCall;
struct lua_State;
class AllInputs;
class MainWindow;
class McpServer;
class MovieFile;

/* Error of a tool, told to the agent */
struct McpError {
    explicit McpError(const QString& t) : text(t) {}
    QString text;
};

/* The tools of the MCP server.
 *
 * run() is called from the thread of the server. The game can only be reached by
 * the game loop thread and at a frame boundary, so the tools give it their work
 * as tasks (see GameTasks). When no game is running, the movie belongs to the UI
 * thread. */
class McpTools {
public:
    McpTools(Context* c, MainWindow* window, McpServer* server);
    ~McpTools();

    /* Forget about the previous agent, when the server is started */
    void reset();

    /* Run a tool, and return the result as defined by MCP */
    QJsonObject run(McpCall& call);

private:
    struct Move;
    struct Condition;

    Context* context;
    MainWindow* window;
    McpServer* server;
    MovieFile* movie();

    /* Receiver of the functions called on the UI thread */
    QObject ui_object;

    /* Current call */
    McpCall* call = nullptr;

    /* Movies that were copied before their first change */
    std::set<std::string> saved_movies;
    QString last_backup;

    /* RAM search of the agent, on its own files */
    MemScanner scanner;
    bool searching = false;

    /* Set after the first memory write in this run of the game, which is not
     * part of the movie */
    int64_t first_write_frame = -1;

    lua_State* lua_state = nullptr;

    /* Last lines printed by Lua */
    std::mutex lua_mutex;
    QStringList lua_lines;
    int64_t lua_next = 0; // number of the next line
    QJsonArray luaLines(int64_t since);

    /* Run a function on the thread that is able to, and wait for it */
    void onGame(std::function<bool()> step);
    void onGameOnce(std::function<void()> function);
    void onUi(std::function<void()> function);
    void onMovieThread(std::function<void()> function);

    void requireMovie();
    void requireSafePath(const QString& path);

    /* Functions called on the thread of the movie */
    void backupMovie();
    void requirePlayback();
    void loadState(int slot, bool branch);
    QJsonObject frameStatus();

    QJsonObject move(const std::shared_ptr<Move>& m);

    QJsonObject status(const QJsonObject& args);
    QJsonObject launchGame(const QJsonObject& args);
    QJsonObject stopGame(const QJsonObject& args);
    QJsonObject setPaused(bool paused);
    QJsonObject advance(const QJsonObject& args);
    QJsonObject seek(const QJsonObject& args);
    QJsonObject advanceUntil(const QJsonObject& args);
    QJsonObject screenshot(const QJsonObject& args, QByteArray& png);
    QJsonObject getInput(const QJsonObject& args);
    QJsonObject setInput(const QJsonObject& args);
    QJsonObject insertFrames(const QJsonObject& args);
    QJsonObject deleteFrames(const QJsonObject& args);
    QJsonObject undo(bool redo);
    QJsonObject setMovieMode(const QJsonObject& args);
    QJsonObject saveMovie(const QJsonObject& args);
    QJsonObject listStates();
    QJsonObject saveStateTool(const QJsonObject& args);
    QJsonObject loadStateTool(const QJsonObject& args);
    QJsonObject listMarkers();
    QJsonObject setMarker(const QJsonObject& args);
    QJsonObject listMemory(const QJsonObject& args);
    QJsonObject readMemory(const QJsonObject& args);
    QJsonObject writeMemory(const QJsonObject& args);
    QJsonObject searchStart(const QJsonObject& args);
    QJsonObject searchFilter(const QJsonObject& args);
    QJsonObject searchResults(const QJsonObject& args);
    QJsonObject runLua(const QJsonObject& args);
    QJsonObject luaScripts(const QJsonObject& args);
    QJsonObject luaConsole(const QJsonObject& args);
};

#endif
