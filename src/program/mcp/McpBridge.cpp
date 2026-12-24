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

#include "McpBridge.h"
#include "McpProtocol.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QMap>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

const char* const NOT_STARTED = "The MCP server of libTAS is not started. Ask the user to open libTAS, and to click on Start in Tools > MCP Server...";

/* How long the calls still running have to finish when the agent closed our
 * input, in ms */
const int GRACE_ON_END = 10000;

class Bridge {
public:
    int run();

private:
    int sock = -1;
    QByteArray sockBuffer, stdinBuffer;
    QJsonObject client; // name and version of the agent
    QJsonArray windowTools; // tools of the running libTAS
    QMap<QString, QJsonValue> pending; // calls that were not answered yet

    static QString key(const QJsonValue& id)
    {
        return QString::fromUtf8(QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact));
    }

    static bool writeAll(int fd, const QByteArray& data)
    {
        ssize_t done = 0;
        while (done < data.size()) {
            ssize_t ret = ::write(fd, data.constData() + done, data.size() - done);
            if (ret < 0) {
                if (errno == EINTR)
                    continue;
                return false;
            }
            done += ret;
        }
        return true;
    }

    static void reply(const QJsonObject& message)
    {
        writeAll(STDOUT_FILENO, McpProtocol::line(message));
    }

    void disconnect();
    bool connect(QString& error);
    void fromAgent(const QByteArray& line);
    void fromWindow(const QByteArray& line);
};

void Bridge::disconnect()
{
    if (sock >= 0)
        close(sock);
    sock = -1;
    sockBuffer.clear();
    windowTools = QJsonArray();

    for (const QJsonValue& id : pending)
        reply(McpProtocol::toolError(id, "The MCP server of libTAS went away during the call. It is not known if the call finished"));
    pending.clear();
}

bool Bridge::connect(QString& error)
{
    if (sock >= 0)
        return true;

    std::string path_error;
    const std::string path = McpProtocol::socketPath(path_error);
    if (path.empty()) {
        error = QString::fromStdString(path_error);
        return false;
    }

    sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = {};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (sock < 0 || ::connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        error = NOT_STARTED;
        disconnect();
        return false;
    }

    /* The first line tells who is there */
    struct timeval timeout = {5, 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    while (!sockBuffer.contains('\n')) {
        char buf[65536];
        ssize_t ret = read(sock, buf, sizeof(buf));
        if (ret < 0 && errno == EINTR)
            continue;
        if (ret <= 0) {
            error = "libTAS did not answer";
            disconnect();
            return false;
        }
        sockBuffer.append(buf, ret);
    }
    const ssize_t end = sockBuffer.indexOf('\n');
    const QJsonObject hello = QJsonDocument::fromJson(sockBuffer.left(end)).object().value("libtas").toObject();
    sockBuffer.remove(0, end + 1);
    if (hello.isEmpty() || hello.contains("error")) {
        error = hello.value("error").toString("libTAS did not answer as expected");
        disconnect();
        return false;
    }
    windowTools = hello.value("tools").toArray();

    if (!writeAll(sock, McpProtocol::line(QJsonObject{{"method", "libtas/client"}, {"params", client}}))) {
        error = NOT_STARTED;
        disconnect();
        return false;
    }
    return true;
}

void Bridge::fromAgent(const QByteArray& line)
{
    if (line.trimmed().isEmpty())
        return;

    QJsonParseError parse_error;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parse_error);
    if (!doc.isObject()) {
        reply(McpProtocol::error(QJsonValue(), -32700, "Not a JSON object: " + parse_error.errorString()));
        return;
    }

    const QJsonObject message = doc.object();
    const QString method = message.value("method").toString();
    const QJsonValue id = message.value("id");
    QString error;

    if (method == "notifications/cancelled") {
        const QJsonValue cancelled = message.value("params").toObject().value("requestId");
        /* A cancelled call must not be answered */
        if (pending.remove(key(cancelled)) && sock >= 0)
            writeAll(sock, McpProtocol::line(message));
        return;
    }

    /* Other notifications, and answers */
    if (id.isUndefined() || method.isEmpty())
        return;

    if (method == "tools/call") {
        if (!connect(error)) {
            reply(McpProtocol::toolError(id, error));
            return;
        }
        pending[key(id)] = id;
        if (!writeAll(sock, McpProtocol::line(message)))
            disconnect();
        return;
    }

    if (method == "initialize")
        client = message.value("params").toObject().value("clientInfo").toObject();
    if (method == "tools/list")
        connect(error);

    /* The tools of the running libTAS are the ones that work, if this program
     * is from another build */
    reply(McpProtocol::answer(message, windowTools.isEmpty() ? McpProtocol::toolList() : windowTools));
}

void Bridge::fromWindow(const QByteArray& line)
{
    const QJsonObject message = QJsonDocument::fromJson(line).object();
    if (message.isEmpty())
        return;

    /* Notifications go through. Only answer the calls that were not cancelled */
    if (message.contains("method") || pending.remove(key(message.value("id"))))
        writeAll(STDOUT_FILENO, line + '\n');
}

int Bridge::run()
{
    bool input_open = true;
    std::chrono::steady_clock::time_point end;

    while (input_open || !pending.isEmpty()) {
        struct pollfd fds[2] = {{input_open ? STDIN_FILENO : -1, POLLIN, 0}, {sock, POLLIN, 0}};
        int timeout = -1;
        if (!input_open) {
            timeout = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now()).count();
            if (timeout <= 0)
                break;
        }
        if (poll(fds, 2, timeout) < 0) {
            if (errno == EINTR)
                continue;
            return 1;
        }

        char buf[65536];
        if (fds[1].revents) {
            ssize_t ret = read(sock, buf, sizeof(buf));
            if (ret > 0) {
                sockBuffer.append(buf, ret);
                ssize_t pos;
                while ((pos = sockBuffer.indexOf('\n')) >= 0) {
                    const QByteArray line = sockBuffer.left(pos);
                    sockBuffer.remove(0, pos + 1);
                    fromWindow(line);
                }
            }
            else if (ret == 0 || (errno != EINTR && errno != EAGAIN)) {
                disconnect();
            }
        }
        if (fds[0].revents) {
            ssize_t ret = read(STDIN_FILENO, buf, sizeof(buf));
            if (ret > 0) {
                stdinBuffer.append(buf, ret);
                ssize_t pos;
                while ((pos = stdinBuffer.indexOf('\n')) >= 0) {
                    const QByteArray line = stdinBuffer.left(pos);
                    stdinBuffer.remove(0, pos + 1);
                    fromAgent(line);
                }
            }
            else if (ret == 0 || errno != EINTR) {
                input_open = false;
                end = std::chrono::steady_clock::now() + std::chrono::milliseconds(GRACE_ON_END);
            }
        }
    }
    return 0;
}

}

int McpBridge::run()
{
    /* Writing to a closed pipe or socket gives an error instead */
    signal(SIGPIPE, SIG_IGN);
    return Bridge().run();
}
