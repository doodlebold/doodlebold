#include "core/text/Characters.h"

#include <QTextBoundaryFinder>

namespace doodlebold::text {

int characterCount(const QString& s) {
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, s);
    int count = 0;
    while (finder.toNextBoundary() > 0)
        ++count;
    return count;
}

QString cutToCharacters(const QString& s, int most) {
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, s);
    qsizetype end = 0;
    for (int i = 0; i < most; ++i) {
        const qsizetype next = finder.toNextBoundary();
        if (next < 0)
            break;
        end = next;
    }
    return s.left(end);
}

}
