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

#include "McpWindow.h"

#include "Context.h"
#include "mcp/McpServer.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QVBoxLayout>

McpWindow::McpWindow(Context* c, McpServer* s, QWidget *parent) : QDialog(parent), context(c), server(s)
{
    setWindowTitle(tr("MCP Server"));
    resize(640, 480);

    QLabel* introLabel = new QLabel(tr("An AI agent that supports MCP can look at the running game, its memory and the movie inputs. It can only change them if you allow it."));
    introLabel->setWordWrap(true);

    stateLabel = new QLabel();
    startButton = new QPushButton();
    startButton->setAutoDefault(false);
    connect(startButton, &QAbstractButton::clicked, this, &McpWindow::slotStart);

    QHBoxLayout* stateLayout = new QHBoxLayout;
    stateLayout->addWidget(stateLabel, 1);
    stateLayout->addWidget(startButton);

    allowBox = new QCheckBox(tr("Allow the agent to make changes"));
    allowBox->setToolTip(tr("Edit and save the movie, advance frames, use savestates, write memory, launch and stop games, change settings and run Lua code, which can access your files. A copy of the movie is saved before the first change."));
    connect(allowBox, &QAbstractButton::clicked, this, &McpWindow::slotAllow);

    QLineEdit* setupLine = new QLineEdit(McpServer::setupCommand());
    setupLine->setReadOnly(true);
    setupLine->setCursorPosition(0);
    QPushButton* copyButton = new QPushButton(tr("Copy"));
    copyButton->setAutoDefault(false);
    connect(copyButton, &QAbstractButton::clicked, this, [setupLine] {
        QGuiApplication::clipboard()->setText(setupLine->text());
    });

    QHBoxLayout* setupLayout = new QHBoxLayout;
    setupLayout->addWidget(setupLine, 1);
    setupLayout->addWidget(copyButton);

    logText = new QPlainTextEdit();
    logText->setReadOnly(true);
    logText->setLineWrapMode(QPlainTextEdit::NoWrap);
    logText->setMaximumBlockCount(10000);
    logText->setPlainText(server->history().join('\n'));
    connect(server, &McpServer::logged, logText, &QPlainTextEdit::appendPlainText);

    QDialogButtonBox* buttonBox = new QDialogButtonBox(QDialogButtonBox::Close);
    buttonBox->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    QVBoxLayout* mainLayout = new QVBoxLayout;
    mainLayout->addWidget(introLabel);
    mainLayout->addLayout(stateLayout);
    mainLayout->addWidget(allowBox);
    mainLayout->addWidget(new QLabel(tr("Command that sets up the agent, once (for Claude Code):")));
    mainLayout->addLayout(setupLayout);
    mainLayout->addWidget(new QLabel(tr("Log:")));
    mainLayout->addWidget(logText, 1);
    mainLayout->addWidget(buttonBox);
    setLayout(mainLayout);

    connect(server, &McpServer::stateChanged, this, &McpWindow::update);
    update();
}

void McpWindow::update()
{
    const QString client = server->clientName();
    if (!server->isStarted())
        stateLabel->setText(tr("The server is stopped"));
    else if (client.isEmpty())
        stateLabel->setText(tr("The server is started, waiting for an agent"));
    else
        stateLabel->setText(tr("Connected to %1").arg(client));

    startButton->setText(server->isStarted() ? tr("Stop") : tr("Start"));
    allowBox->setChecked(server->changesAllowed());
}

void McpWindow::slotStart()
{
    if (server->isStarted()) {
        server->stop();
        return;
    }

    QString error;
    if (!server->start(error))
        QMessageBox::warning(this, tr("MCP Server"), error);
}

void McpWindow::slotAllow(bool checked)
{
    server->setChangesAllowed(checked);
    context->config.mcp_allow_changes = checked;
    context->config.saveMcpSettings();
}
