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

#ifndef LIBTAS_MCPWINDOW_H_INCLUDED
#define LIBTAS_MCPWINDOW_H_INCLUDED

#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>

struct Context;
class McpServer;

/* Start and stop the MCP server, and see what the agent does. Closing the window
 * does not stop the server */
class McpWindow : public QDialog {
    Q_OBJECT

public:
    McpWindow(Context* c, McpServer* server, QWidget *parent = Q_NULLPTR);

private:
    Context* context;
    McpServer* server;

    QLabel* stateLabel;
    QPushButton* startButton;
    QCheckBox* allowBox;
    QPlainTextEdit* logText;

private slots:
    void update();
    void slotStart();
    void slotAllow(bool checked);
};

#endif
