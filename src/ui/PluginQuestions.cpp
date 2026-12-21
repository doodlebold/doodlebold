#include "ui/PluginQuestions.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>

namespace doodlebold::plugin_questions {

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("PluginQuestions", text);
}

}

NewPluginAnswer askAboutNew(QWidget* parent, const QString& path) {
    QMessageBox box(QMessageBox::Warning, tr("Load a Plugin?"),
                    tr("Doodlebold found a format plugin it hasn't loaded before, or one that changed since:\n\n%1\n\nA plugin runs "
                       "in a restricted process of its own, but it reads and writes the files you open and save with it. Load only "
                       "plugins you trust.")
                        .arg(QDir::toNativeSeparators(path)),
                    QMessageBox::NoButton, parent);
    box.setTextFormat(Qt::PlainText);  // the plugin's path or name, which isn't markup
    QAbstractButton* load = box.addButton(tr("Load It"), QMessageBox::AcceptRole);
    QAbstractButton* later = box.addButton(tr("Not Now"), QMessageBox::RejectRole);
    QAbstractButton* never = box.addButton(tr("Never"), QMessageBox::DestructiveRole);
    box.setDefaultButton(qobject_cast<QPushButton*>(later));
    box.setEscapeButton(later);
    box.exec();
    if (box.clickedButton() == load)
        return NewPluginAnswer::Load;
    return box.clickedButton() == never ? NewPluginAnswer::Never : NewPluginAnswer::NotNow;
}

bool keepWaitingFor(QWidget* parent, const QString& plugin) {
    QMessageBox box(QMessageBox::Question, tr("A Plugin Isn't Answering"),
                    tr("The plugin %1 has sent nothing for a while. A large file can take long. Wait for it, or stop it?").arg(plugin),
                    QMessageBox::NoButton, parent);
    box.setTextFormat(Qt::PlainText);  // the plugin's path or name, which isn't markup
    QAbstractButton* wait = box.addButton(tr("Wait"), QMessageBox::AcceptRole);
    box.addButton(tr("Stop It"), QMessageBox::RejectRole);
    box.setDefaultButton(qobject_cast<QPushButton*>(wait));
    box.exec();
    return box.clickedButton() == wait;
}

bool keepOffAfterCrash(QWidget* parent, const QString& path) {
    QMessageBox box(QMessageBox::Warning, tr("A Plugin Crashed"),
                    tr("When Doodlebold last ran, it crashed inside the plugin\n\n%1\n\nIt wasn't loaded this time. Keep it turned off? "
                       "Options > Plugins can turn it on again.")
                        .arg(QDir::toNativeSeparators(path)),
                    QMessageBox::NoButton, parent);
    box.setTextFormat(Qt::PlainText);  // the plugin's path or name, which isn't markup
    QAbstractButton* keepOff = box.addButton(tr("Keep It Off"), QMessageBox::AcceptRole);
    box.addButton(tr("Load It Again"), QMessageBox::RejectRole);
    box.setDefaultButton(qobject_cast<QPushButton*>(keepOff));
    box.exec();
    return box.clickedButton() == keepOff;
}

}
