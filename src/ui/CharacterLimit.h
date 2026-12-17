#pragma once

class QLineEdit;

namespace doodlebold {

// Keeps a field to `most` characters as the eye sees them (text::characterCount), as QLineEdit::setMaxLength does in UTF-16
// units: a key or paste past the limit is cut where it goes in, the text after the cursor stays, and a longer text set into the
// field is cut at its end.
void limitCharacters(QLineEdit* edit, int most);

}
