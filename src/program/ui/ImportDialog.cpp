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

#include "ImportDialog.h"

#include "Config.h"

#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>

void ImportDialog::ask(const Config& config, const std::filesystem::path& original_configdir)
{
    if (!config.canImport(original_configdir))
        return;

    QMessageBox box;
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle("Chaotic libTAS");
    box.setText(QObject::tr("Do you want to copy your existing libTAS settings and data to Chaotic libTAS?"));
    box.setInformativeText(QObject::tr("This copies the settings of the program and of each game, the downloaded libraries, the Steam files and the backup movies. Savestates are not copied. The original libTAS keeps its own copy."));

    QCheckBox* prefixBox = nullptr;
    if (config.canMovePrefixes(original_configdir)) {
        prefixBox = new QCheckBox(QObject::tr("Move the Proton prefixes, with the game saves they have"));
        prefixBox->setToolTip(QObject::tr("They are moved and not copied because they can take gigabytes. The original libTAS will not have them anymore."));
        prefixBox->setChecked(true);
        box.setCheckBox(prefixBox);
    }

    QPushButton* copyButton = box.addButton(QObject::tr("Copy"), QMessageBox::AcceptRole);
    QPushButton* skipButton = box.addButton(QObject::tr("Don't Copy"), QMessageBox::DestructiveRole);
    QPushButton* laterButton = box.addButton(QObject::tr("Ask Later"), QMessageBox::RejectRole);
    box.setDefaultButton(copyButton);
    /* Also when closing the dialog */
    box.setEscapeButton(laterButton);
    box.exec();

    if (box.clickedButton() == copyButton) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const std::string errors = config.importSettings(original_configdir, prefixBox && prefixBox->isChecked());
        QApplication::restoreOverrideCursor();

        if (!errors.empty())
            QMessageBox::warning(nullptr, "Chaotic libTAS", QObject::tr("Some files could not be imported:") + "\n\n" + QString::fromStdString(errors));
    }
    else if (box.clickedButton() != skipButton)
        return;

    config.setImportAsked();
}
