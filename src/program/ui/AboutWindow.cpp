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

#include "AboutWindow.h"

#include "Context.h"
#include "config.h"
#include "../shared/version.h"

#include <QtCore/QStringList>
#include <QtCore/QSysInfo>
#include <QtCore/QTimer>
#include <QtGui/QClipboard>
#include <QtGui/QFont>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtSvg/QSvgRenderer>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <filesystem>
#include <system_error>

static const int LOGO_HEIGHT = 128;

AboutWindow::AboutWindow(Context* c, QWidget *parent) : QDialog(parent), context(c)
{
    setWindowTitle(tr("About libTAS"));

    /* Draw the logo at the resolution of the screen */
    QSvgRenderer renderer(QString(":/logo.svg"));
    const QSize logoSize = renderer.defaultSize().scaled(LOGO_HEIGHT * 2, LOGO_HEIGHT, Qt::KeepAspectRatio);
    QPixmap logo(logoSize * devicePixelRatioF());
    logo.fill(Qt::transparent);
    QPainter painter(&logo);
    renderer.render(&painter);
    painter.end();
    logo.setDevicePixelRatio(devicePixelRatioF());
    QLabel* logoLabel = new QLabel();
    logoLabel->setPixmap(logo);
    logoLabel->setAlignment(Qt::AlignCenter);

    const QString version = QString("libTAS %1.%2.%3").arg(MAJORVERSION).arg(MINORVERSION).arg(PATCHVERSION);
    QLabel* versionLabel = new QLabel(version);
    versionLabel->setAlignment(Qt::AlignCenter);
    QFont versionFont = versionLabel->font();
    versionFont.setBold(true);
    versionFont.setPointSizeF(versionFont.pointSizeF() * 1.6);
    versionLabel->setFont(versionFont);

    QStringList copiedLines(version);
    QFormLayout* infoLayout = new QFormLayout;
    infoLayout->setFormAlignment(Qt::AlignHCenter | Qt::AlignTop);
    infoLayout->setLabelAlignment(Qt::AlignRight);
    const auto lines = buildInfo();
    for (const auto& line : lines) {
        QLabel* valueLabel = new QLabel(line.second);
        valueLabel->setTextFormat(Qt::PlainText);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        infoLayout->addRow(line.first + ":", valueLabel);
        copiedLines << line.first + ": " + line.second;
    }

    QDialogButtonBox* buttonBox = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    QPushButton* copyButton = buttonBox->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
    copyButton->setToolTip(tr("Copy the version and the information above, for example for a bug report"));
    copyButton->setAutoDefault(false);
    const QString copiedText = copiedLines.join('\n');
    connect(copyButton, &QAbstractButton::clicked, this, [copyButton, copiedText] {
        QGuiApplication::clipboard()->setText(copiedText);
        copyButton->setText(tr("Copied"));
        QTimer::singleShot(1500, copyButton, [copyButton] { copyButton->setText(tr("Copy")); });
    });

    QVBoxLayout* mainLayout = new QVBoxLayout;
    mainLayout->setSpacing(12);
    mainLayout->addWidget(logoLabel);
    mainLayout->addWidget(versionLabel);
    mainLayout->addLayout(infoLayout);
    mainLayout->addWidget(buttonBox);
    mainLayout->setSizeConstraint(QLayout::SetFixedSize);
    setLayout(mainLayout);
}

QList<QPair<QString, QString>> AboutWindow::buildInfo() const
{
    QList<QPair<QString, QString>> info;

#ifdef LIBTAS_INTERIM_COMMIT
    QString commit = LIBTAS_INTERIM_COMMIT;
#ifdef LIBTAS_INTERIM_BRANCH
    commit += QString(" (%1)").arg(LIBTAS_INTERIM_BRANCH);
#endif
    info.append({tr("Commit"), commit});
#ifdef LIBTAS_INTERIM_DATE
    info.append({tr("Commit date"), LIBTAS_INTERIM_DATE});
#endif
#else
    info.append({tr("Build"), tr("release")});
#endif

    /* The names of Qt are the same on every system, unlike the ones of uname */
    info.append({tr("CPU architecture"), QSysInfo::buildCpuArchitecture()});

    std::error_code ec;
    info.append({tr("32-bit games"), std::filesystem::exists(context->libtas32path, ec) ? tr("supported") : tr("not supported")});

#if defined(__clang__)
    info.append({tr("Compiler"), "Clang " __clang_version__});
#elif defined(__GNUC__)
    info.append({tr("Compiler"), "GCC " __VERSION__});
#endif

    QString qt = qVersion();
    if (qt != QT_VERSION_STR)
        qt += tr(" (built with %1)").arg(QT_VERSION_STR);
    info.append({tr("Qt"), qt});

    if (qEnvironmentVariableIsSet("APPIMAGE"))
        info.append({tr("Package"), "AppImage"});
    info.append({tr("System"), QSysInfo::prettyProductName()});
    info.append({tr("Kernel"), QSysInfo::kernelType() + " " + QSysInfo::kernelVersion()});
    info.append({tr("Display"), QGuiApplication::platformName()});

    return info;
}
