#pragma once

#include <QDropEvent>

namespace doodlebold {

// Takes files dragged in from another program, always as a copy: they are only read. The action offered can be a move (Shift held),
// and a program told that its files were moved deletes them, as Windows' Explorer does.
inline void acceptFilesAsCopy(QDropEvent* event) {
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

}
