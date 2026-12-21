// Built into the unit tests (tests/CMakeLists.txt).
//
// Some of the code under test saves settings, and on Windows they went to the registry, where the program installed on the machine
// keeps its own: a run left the test plugins' choices there. So each test program saves to an ini file in a folder of its own,
// deleted when it ends. An ini file because setPath can't move Windows's native format, the registry. Set before main, so that the
// test environments, which save settings too, are covered whatever order they are set up in.

#include <QSettings>
#include <QTemporaryDir>

namespace {

class OwnSettings {
public:
    OwnSettings() {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, folder_.path());
    }

private:
    QTemporaryDir folder_;
};

[[maybe_unused]] const OwnSettings kOwnSettings;

}
