#include "ui/CharacterLimit.h"

#include "core/text/Characters.h"

#include <QLineEdit>
#include <QValidator>

#include <algorithm>

namespace doodlebold {

namespace {

class CharacterLimitValidator : public QValidator {
public:
    CharacterLimitValidator(int most, QObject* parent) : QValidator(parent), m_most(most) {}

    // The text before the cursor holds what was just typed or pasted: it is cut to the room the text after the cursor leaves.
    State validate(QString& input, int& pos) const override {
        if (text::characterCount(input) <= m_most)
            return Acceptable;
        const QString after = input.mid(pos);
        const QString before = text::cutToCharacters(input.left(pos), std::max(0, m_most - text::characterCount(after)));
        input = before + after;
        pos = int(before.size());
        return Acceptable;
    }

private:
    int m_most;
};

}

void limitCharacters(QLineEdit* edit, int most) {
    edit->setValidator(new CharacterLimitValidator(most, edit));
    if (text::characterCount(edit->text()) > most)  // a text already in the field, cut as setMaxLength cuts it
        edit->setText(text::cutToCharacters(edit->text(), most));
}

}
