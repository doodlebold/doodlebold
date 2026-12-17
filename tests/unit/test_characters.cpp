#include "core/text/Characters.h"

#include <gtest/gtest.h>

using namespace doodlebold;

namespace {

// Written as escapes, so every compiler reads the same characters.
const QString kSmile = QStringLiteral("\U0001F600");          // one emoji: a surrogate pair
const QString kFlag = QStringLiteral("\U0001F1EF\U0001F1F5");  // one flag: two regional letters, two pairs
const QString kAccentedE = QStringLiteral("é");          // e and a combining acute accent

}

// An emoji, a flag or a letter with a combining accent is one character, as the eye sees it.
TEST(Characters, EmojiCountsAsOne) {
    EXPECT_EQ(text::characterCount(QStringLiteral("abc")), 3);
    EXPECT_EQ(text::characterCount(kSmile), 1);
    EXPECT_EQ(text::characterCount(kFlag), 1);
    EXPECT_EQ(text::characterCount(kAccentedE), 1);
    EXPECT_EQ(text::characterCount(QStringLiteral("ab") + kFlag + kSmile + kAccentedE), 5);
    EXPECT_EQ(text::characterCount(QString()), 0);
}

// A cut keeps whole characters: never half a surrogate pair, a flag's one letter or a letter without its accent.
TEST(Characters, CutNeverSplitsOne) {
    EXPECT_EQ(text::cutToCharacters(QStringLiteral("ab") + kSmile + QStringLiteral("c"), 3), QStringLiteral("ab") + kSmile);
    EXPECT_EQ(text::cutToCharacters(QStringLiteral("ab") + kSmile, 2), QStringLiteral("ab"));
    EXPECT_EQ(text::cutToCharacters(kFlag + kFlag, 1), kFlag);
    EXPECT_EQ(text::cutToCharacters(QStringLiteral("a") + kAccentedE + QStringLiteral("b"), 2), QStringLiteral("a") + kAccentedE);
    EXPECT_EQ(text::cutToCharacters(QStringLiteral("abc"), 5), QStringLiteral("abc"));
    EXPECT_EQ(text::cutToCharacters(QStringLiteral("abc"), 0), QString());
}
