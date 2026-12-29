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

#ifndef LIBTAS_ABOUTWINDOW_H_INCLUDED
#define LIBTAS_ABOUTWINDOW_H_INCLUDED

#include <QtCore/QList>
#include <QtCore/QPair>
#include <QtCore/QString>
#include <QtWidgets/QDialog>

struct Context;

/* Show the logo, the version, and details about the build and the system that
 * can be copied into a bug report */
class AboutWindow : public QDialog {
    Q_OBJECT

public:
    AboutWindow(Context* c, QWidget *parent = Q_NULLPTR);

private:
    Context* context;

    /* Name and value of each line of information */
    QList<QPair<QString, QString>> buildInfo() const;
};

#endif
