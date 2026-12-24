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

#ifndef LIBTAS_MCPSERVER_H_INCLUDED
#define LIBTAS_MCPSERVER_H_INCLUDED

#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <atomic>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

struct Context;
class MainWindow;
class McpTools;

/* A call of a tool by the agent */
struct McpCall {
    QJsonValue id;
    QString tool;
    QJsonObject arguments;
    QJsonValue progress_token;
    int connection = 0;
    std::atomic<bool> cancelled = false;
};

/* MCP server, which lets an AI agent use the running libTAS.
 *
 * It listens on a socket for the program started by the agent (McpBridge). One
 * thread reads the socket, another one runs the calls, one at a time. The calls
 * don't touch the game or the movie from that thread, see McpTools. */
class McpServer : public QObject {
    Q_OBJECT

public:
    McpServer(Context* c, MainWindow* window);
    ~McpServer();

    /* These are called by the UI thread */
    bool start(QString& error);
    void stop();
    bool isStarted() const {return started;}

    /* Name of the connected agent, or an empty string */
    QString clientName();

    bool changesAllowed() const {return allow_changes;}
    void setChangesAllowed(bool allowed) {allow_changes = allowed;}

    /* Lines logged so far */
    QStringList history();

    /* Command that adds the server to an agent */
    static QString setupCommand();

    /* Send a notification that a call is still running */
    void sendProgress(const McpCall& call, int seconds);

signals:
    /* Started, stopped, or an agent came or left */
    void stateChanged();
    void logged(QString line);

private:
    void readLoop();
    void callLoop();
    void acceptClient();
    void dropClient();
    void handleLine(const QByteArray& line);
    void runCall(McpCall& call);
    bool send(int connection, const QJsonObject& message);
    void log(const QString& text);

    std::unique_ptr<McpTools> tools;

    std::mutex log_mutex;
    QStringList log_lines;

    std::atomic<bool> started = false;
    std::atomic<bool> stopping = false;
    std::atomic<bool> allow_changes = false;

    int listen_fd = -1;
    int wake_fd = -1; // eventfd to wake the reading thread up
    std::string socket_path;
    std::thread read_thread, call_thread;

    /* Client, protected by the mutex. Only the reading thread changes it */
    std::mutex client_mutex;
    int client_fd = -1;
    int connection = 0; // number of the current connection
    QString client_name;
    QByteArray buffer;

    /* Calls waiting, the first one is running */
    std::mutex calls_mutex;
    std::condition_variable calls_changed;
    std::list<std::shared_ptr<McpCall>> calls;
};

#endif
