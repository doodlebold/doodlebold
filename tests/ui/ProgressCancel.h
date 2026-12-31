#pragma once

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QProgressDialog>
#include <QPushButton>
#include <QTimer>

#include <utility>

namespace doodlebold::test {

// While it lives, presses Cancel on the first progress dialog that shows, as a painter does, and keeps what the dialog said. With
// `halfWritten`, only once that file is there, or the temporary one beside it, named after it, that is written first: so the job is
// stopped while writing it. The job under test must outlast the dialog's delay
// (kProgressShowsAfterMs) by far: one that ends first shows none, and `pressed` stays false.
class ProgressCancel {
public:
    explicit ProgressCancel(QString halfWritten = {}) : m_halfWritten(std::move(halfWritten)) {
        QObject::connect(&m_look, &QTimer::timeout, [this] { pressOnceShown(); });
        m_look.start(kLookEveryMs);
    }

    bool pressed = false;
    QString title;
    QString text;

private:
    static constexpr int kLookEveryMs = 5;

    void pressOnceShown() {
        auto* dialog = qobject_cast<QProgressDialog*>(QApplication::activeModalWidget());
        if (pressed || !dialog || (!m_halfWritten.isEmpty() && !beingWritten()))
            return;
        auto* cancel = dialog->findChild<QPushButton*>();
        if (!cancel)
            return;
        title = dialog->windowTitle();
        text = dialog->labelText();
        pressed = true;
        cancel->click();
    }

    bool beingWritten() const {
        const QFileInfo target(m_halfWritten);
        return !target.dir().entryList({target.fileName() + QLatin1Char('*')}, QDir::Files).isEmpty();
    }

    QString m_halfWritten;
    QTimer m_look;
};

}
