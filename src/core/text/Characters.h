#pragma once

#include <QString>

// Names are limited to a number of characters as the eye sees them (grapheme clusters): an emoji, a flag or a letter with a
// combining accent is one character, though it takes several UTF-16 units in a QString.
namespace doodlebold::text {

int characterCount(const QString& s);

// The first `most` characters of s; a cut never splits one.
QString cutToCharacters(const QString& s, int most);

}
