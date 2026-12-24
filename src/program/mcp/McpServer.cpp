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

#include "McpServer.h"
#include "McpProtocol.h"
#include "McpTools.h"

#include "Context.h"
#include "ui/MainWindow.h"

#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* A line longer than this is not a message */
static const int MAX_LINE = 32*1024*1024;

McpServer::McpServer(Context* c, MainWindow* window) : QObject(window), tools(new McpTools(c, window, this))
{
    allow_changes = c->config.mcp_allow_changes;
}

McpServer::~McpServer()
{
    stop();
}

QString McpServer::setupCommand()
{
    /* Inside an AppImage, our own path only exists while it runs */
    std::error_code ec;
    const char* appimage = getenv("APPIMAGE");
    const std::string path = appimage ? appimage : std::filesystem::read_symlink("/proc/self/exe", ec).string();

    QString quoted = QString::fromStdString(path);
    quoted.replace("'", "'\\''");

    const char* name = getenv("LIBTAS_MCP_NAME");
    const QString env = (name && *name) ? QString(" -e LIBTAS_MCP_NAME='%1'").arg(name) : "";
    return QString("claude mcp add libtas%1 -- '%2' --mcp-bridge").arg(env, quoted);
}

bool McpServer::start(QString& error)
{
    if (started)
        return true;

    std::string path_error;
    socket_path = McpProtocol::socketPath(path_error);
    if (socket_path.empty()) {
        error = QString::fromStdString(path_error);
        return false;
    }

    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, socket_path.c_str(), sizeof(addr.sun_path) - 1);
    const struct sockaddr* saddr = reinterpret_cast<const struct sockaddr*>(&addr);

    /* The file stays there when libTAS is killed, so check if it is served */
    int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const bool served = (probe >= 0) && (::connect(probe, saddr, sizeof(addr)) == 0);
    if (probe >= 0)
        close(probe);
    if (served) {
        error = "Another libTAS has its MCP server started. Set the environment variable LIBTAS_MCP_NAME to another name, for libTAS and for its agent, to use both";
        return false;
    }
    unlink(socket_path.c_str());

    /* The game must not inherit these */
    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    wake_fd = eventfd(0, EFD_CLOEXEC);
    if (listen_fd < 0 || wake_fd < 0 || bind(listen_fd, saddr, sizeof(addr)) < 0 || listen(listen_fd, 4) < 0) {
        error = QString("Could not create the socket %1: %2").arg(socket_path.c_str(), strerror(errno));
        if (listen_fd >= 0) close(listen_fd);
        if (wake_fd >= 0) close(wake_fd);
        listen_fd = wake_fd = -1;
        return false;
    }

    stopping = false;
    started = true;
    tools->reset();
    read_thread = std::thread(&McpServer::readLoop, this);
    call_thread = std::thread(&McpServer::callLoop, this);
    log("Server started");
    emit stateChanged();
    return true;
}

void McpServer::stop()
{
    if (!started)
        return;

    {
        std::scoped_lock lock(calls_mutex);
        stopping = true;
        for (auto& call : calls)
            call->cancelled = true;
    }
    calls_changed.notify_all();
    eventfd_write(wake_fd, 1);

    call_thread.join();
    read_thread.join();

    close(listen_fd);
    close(wake_fd);
    listen_fd = wake_fd = -1;
    unlink(socket_path.c_str());
    calls.clear();

    started = false;
    log("Server stopped");
    emit stateChanged();
}

QString McpServer::clientName()
{
    std::scoped_lock lock(client_mutex);
    return client_name;
}

void McpServer::log(const QString& text)
{
    const QString line = QDateTime::currentDateTime().toString("HH:mm:ss ") + text;
    {
        std::scoped_lock lock(log_mutex);
        log_lines.append(line);
        if (log_lines.size() > 10000)
            log_lines.removeFirst();
    }
    emit logged(line);
}

QStringList McpServer::history()
{
    std::scoped_lock lock(log_mutex);
    return log_lines;
}

bool McpServer::send(int conn, const QJsonObject& message)
{
    std::scoped_lock lock(client_mutex);
    if (client_fd < 0 || conn != connection)
        return false;

    const QByteArray data = McpProtocol::line(message);
    ssize_t done = 0;
    while (done < data.size()) {
        ssize_t ret = ::send(client_fd, data.constData() + done, data.size() - done, MSG_NOSIGNAL);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            /* The agent is gone or stuck. The reading thread drops it */
            shutdown(client_fd, SHUT_RDWR);
            return false;
        }
        done += ret;
    }
    return true;
}

void McpServer::sendProgress(const McpCall& call, int seconds)
{
    if (call.progress_token.isUndefined() || call.progress_token.isNull())
        return;
    send(call.connection, QJsonObject{{"jsonrpc", "2.0"}, {"method", "notifications/progress"},
        {"params", QJsonObject{{"progressToken", call.progress_token}, {"progress", seconds},
            {"message", QString("%1 is still running").arg(call.tool)}}}});
}

void McpServer::acceptClient()
{
    int fd = accept4(listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0)
        return;

    struct timeval timeout = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    /* The directory of the socket is private already, but /tmp may be used */
    struct ucred cred = {};
    socklen_t len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0 || cred.uid != getuid()) {
        close(fd);
        return;
    }

    if (client_fd >= 0) {
        const QByteArray refusal = McpProtocol::line(QJsonObject{{"libtas", QJsonObject{{"error", "Another agent is connected to libTAS"}}}});
        ::send(fd, refusal.constData(), refusal.size(), MSG_NOSIGNAL);
        close(fd);
        return;
    }

    int conn;
    {
        std::scoped_lock lock(client_mutex);
        client_fd = fd;
        conn = ++connection;
        client_name = "unknown agent";
        buffer.clear();
    }
    send(conn, QJsonObject{{"libtas", QJsonObject{{"build", McpProtocol::build()}, {"tools", McpProtocol::toolList()}}}});
}

void McpServer::dropClient()
{
    {
        std::scoped_lock lock(calls_mutex);
        for (auto& call : calls)
            call->cancelled = true;
    }
    {
        std::scoped_lock lock(client_mutex);
        close(client_fd);
        client_fd = -1;
        client_name.clear();
    }
    if (!stopping)
        log("Agent disconnected");
    emit stateChanged();
}

void McpServer::readLoop()
{
    while (!stopping) {
        struct pollfd fds[3] = {{wake_fd, POLLIN, 0}, {listen_fd, POLLIN, 0}, {client_fd, POLLIN, 0}};
        if (poll(fds, 3, -1) < 0)
            continue;
        if (stopping)
            break;

        if (fds[2].revents) {
            char buf[65536];
            ssize_t ret = read(client_fd, buf, sizeof(buf));
            if (ret > 0) {
                buffer.append(buf, ret);
                ssize_t pos;
                while ((pos = buffer.indexOf('\n')) >= 0) {
                    const QByteArray line = buffer.left(pos);
                    buffer.remove(0, pos + 1);
                    handleLine(line);
                }
                if (buffer.size() > MAX_LINE)
                    dropClient();
            }
            else if (ret == 0 || errno != EINTR) {
                dropClient();
            }
        }
        if (fds[1].revents)
            acceptClient();
    }
    if (client_fd >= 0)
        dropClient();
}

void McpServer::handleLine(const QByteArray& line)
{
    const QJsonObject message = QJsonDocument::fromJson(line).object();
    const QString method = message.value("method").toString();
    const QJsonObject params = message.value("params").toObject();

    if (method == "libtas/client") {
        const QString name = params.value("name").toString("unknown agent") + " " + params.value("version").toString();
        {
            std::scoped_lock lock(client_mutex);
            client_name = name.trimmed();
        }
        log("Agent connected: " + name.trimmed());
        emit stateChanged();
    }
    else if (method == "notifications/cancelled") {
        std::scoped_lock lock(calls_mutex);
        for (auto& call : calls) {
            if (call->id == params.value("requestId"))
                call->cancelled = true;
        }
    }
    else if (method == "tools/call") {
        auto call = std::make_shared<McpCall>();
        call->id = message.value("id");
        call->tool = params.value("name").toString();
        call->arguments = params.value("arguments").toObject();
        call->progress_token = params.value("_meta").toObject().value("progressToken");
        call->connection = connection;
        {
            std::scoped_lock lock(calls_mutex);
            calls.push_back(call);
        }
        calls_changed.notify_all();
    }
}

void McpServer::callLoop()
{
    while (true) {
        std::shared_ptr<McpCall> call;
        {
            std::unique_lock lock(calls_mutex);
            calls_changed.wait(lock, [this] { return stopping || !calls.empty(); });
            if (stopping)
                return;
            call = calls.front();
        }
        if (!call->cancelled)
            runCall(*call);

        std::scoped_lock lock(calls_mutex);
        if (!calls.empty())
            calls.pop_front();
    }
}

void McpServer::runCall(McpCall& call)
{
    QElapsedTimer timer;
    timer.start();

    QJsonObject answer;
    QString outcome = "ok";
    try {
        const McpProtocol::Tool* tool = McpProtocol::findTool(call.tool);
        if (!tool)
            throw McpError(QString("There is no tool named \"%1\"").arg(call.tool));
        for (const char* name : tool->required) {
            if (!call.arguments.contains(name))
                throw McpError(QString("The argument \"%1\" is missing").arg(name));
        }
        if (tool->changes && !allow_changes)
            throw McpError("The user did not allow changes. Ask them to tick \"Allow the agent to make changes\" in Tools > MCP Server...");

        answer = McpProtocol::result(call.id, tools->run(call));
    }
    catch (const McpError& e) {
        outcome = "error: " + e.text;
        answer = McpProtocol::toolError(call.id, e.text);
    }

    if (call.cancelled)
        outcome = "cancelled";
    else if (!send(call.connection, answer))
        outcome += " (not received by the agent)";

    QString arguments = QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact));
    if (arguments.size() > 200)
        arguments = arguments.left(200) + "...";
    log(QString("%1 %2: %3 (%4 ms)").arg(call.tool, arguments, outcome).arg(timer.elapsed()));
}
