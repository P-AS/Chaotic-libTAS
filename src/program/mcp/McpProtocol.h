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

#ifndef LIBTAS_MCPPROTOCOL_H_INCLUDED
#define LIBTAS_MCPPROTOCOL_H_INCLUDED

#include <QtCore/QByteArray>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <string>
#include <vector>

/* The parts of the MCP server shared by its two ends: the running libTAS
 * (McpServer), and the program that an agent starts (McpBridge).
 *
 * MCP (Model Context Protocol) is JSON-RPC 2.0, with one message per line. */
namespace McpProtocol {

    struct Tool {
        const char* name;
        const char* description;
        const char* schema; // properties of the arguments, in JSON
        std::vector<const char*> required;
        bool changes; // refused unless the user allowed changes
    };

    const std::vector<Tool>& tools();
    const Tool* findTool(const QString& name);

    /* List of tools, as answered to `tools/list` */
    QJsonArray toolList();

    /* Path of the socket. It is in a directory that only the user can access,
     * which is created if needed. Returns an empty string on error. The
     * LIBTAS_MCP_NAME environment variable gives another socket, to use a
     * second libTAS */
    std::string socketPath(std::string& error);

    /* Build the messages */
    QByteArray line(const QJsonObject& message);
    QJsonObject result(const QJsonValue& id, const QJsonObject& result);
    QJsonObject error(const QJsonValue& id, int code, const QString& text);
    QJsonObject toolError(const QJsonValue& id, const QString& text);

    /* Answer to any request that is not a tool call. */
    QJsonObject answer(const QJsonObject& request, const QJsonArray& tools);

    /* Version and commit of this program */
    QString build();
}

#endif
