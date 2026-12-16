#include "core/io/FileIo.h"
#include "core/io/FormatRegistry.h"
#include "core/io/PluginHost.h"
#include "core/io/PluginLoader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include <cstdio>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <tlhelp32.h>
#endif

using namespace doodlebold;

namespace {

// The helper the plugins run in, as this build made it.
const bool kHelperFound = (io::PluginHost::setHelperPath(QStringLiteral(DOODLEBOLD_PLUGIN_HOST)), true);

io::PluginChoice allowAll(const QString&) {
    return io::PluginChoice::Allowed;
}

QString pluginFolder(const char* variant) {
    return QDir(QStringLiteral(DOODLEBOLD_TEST_PLUGIN_DIR)).filePath(QString::fromLatin1(variant));
}

// A registry with the misbehaving plugin `variant` (tests/plugins/misbehaving_plugin.c) loaded.
std::unique_ptr<FormatRegistry> registryWith(const char* variant) {
    auto registry = std::make_unique<FormatRegistry>();
    const auto report = io::loadFormatPlugins(*registry, {pluginFolder(variant)}, allowAll);
    EXPECT_EQ(report.loaded, QStringList{QStringLiteral("Misbehaving")}) << qPrintable(report.notes.join(QLatin1Char('\n')));
    return registry;
}

QString fileWith(const QTemporaryDir& dir, const QByteArray& bytes) {
    const QString path = dir.filePath(QStringLiteral("test.misbehaving"));
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
    return path;
}

// The hang handler and time for one test, then the program's own again.
struct HangAnswers {
    explicit HangAnswers(std::vector<bool> answers) : m_answers(std::move(answers)) {
        io::PluginHost::hangSeconds() = 1;
        io::PluginHost::setHangHandler([this](const QString&) {
            const bool wait = asked < m_answers.size() && m_answers[asked];
            ++asked;
            return wait;
        });
    }
    ~HangAnswers() {
        io::PluginHost::hangSeconds() = 15;
        io::PluginHost::setHangHandler([](const QString&) { return true; });
    }
    HangAnswers(const HangAnswers&) = delete;
    HangAnswers& operator=(const HangAnswers&) = delete;

    std::size_t asked = 0;

private:
    std::vector<bool> m_answers;
};

}

// A plugin's crash ends its helper, not Doodlebold: the call fails, and the next one starts a helper again.
TEST(PluginHost, APluginThatCrashesFailsTheCallAndDoodleboldGoesOn) {
    const auto registry = registryWith("crash");
    QTemporaryDir dir;
    const QString path = fileWith(dir, "anything");
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto loaded = io::loadFile(path, *registry);
        ASSERT_FALSE(loaded.ok());
        EXPECT_EQ(loaded.error().kind, FileError::Kind::PluginFailed);
        EXPECT_TRUE(loaded.error().detail.contains(QStringLiteral("Misbehaving")) ||
                    loaded.error().detail.contains(QStringLiteral("crashed")))
            << qPrintable(loaded.error().describe());
    }
}

// A Doodlebold just updated starts its own helper while one of the version before still runs: Windows doesn't let a running
// program's file be replaced.
TEST(PluginHost, AChangedHelperStartsWhileTheOneBeforeStillRuns) {
    const auto before = registryWith("hang");  // its helper waits for a call
    const QString helper = io::PluginHost::helperPath();
    QTemporaryDir dir;
    const QString changed = dir.filePath(QFileInfo(helper).fileName());
    ASSERT_TRUE(QFile::copy(helper, changed));
    QFile f(changed);
    ASSERT_TRUE(f.open(QIODevice::Append));
    f.write("x");  // past the program's end, where it changes nothing it does
    f.close();
    io::PluginHost::setHelperPath(changed);
    registryWith("crash");  // checks that it loads
    io::PluginHost::setHelperPath(helper);
}

// Nothing is stopped without asking: the user is asked after the hang time, Wait waits as long again, and Stop ends it.
TEST(PluginHost, AHangingPluginIsStoppedOnlyWhenTheUserSaysSo) {
    const auto registry = registryWith("hang");
    QTemporaryDir dir;
    const HangAnswers answers({true, false});
    const auto loaded = io::loadFile(fileWith(dir, "anything"), *registry);
    ASSERT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.error().kind, FileError::Kind::PluginFailed);
    EXPECT_TRUE(loaded.error().detail.contains(QStringLiteral("stopped"))) << qPrintable(loaded.error().describe());
    EXPECT_EQ(answers.asked, 2u) << "asked, told to wait, asked again, told to stop";
}

// A plugin can hang as it loads too, where Doodlebold waits for its description.
TEST(PluginHost, APluginHangingAsItLoadsIsStoppedWhenTheUserSaysSo) {
    const HangAnswers answers({false});
    FormatRegistry registry;
    const auto report = io::loadFormatPlugins(registry, {pluginFolder("hang_on_load")}, allowAll);
    EXPECT_TRUE(report.loaded.isEmpty());
    EXPECT_TRUE(report.notes.join(QLatin1Char(' ')).contains(QStringLiteral("stopped"))) << qPrintable(report.notes.join(QLatin1Char('\n')));
    EXPECT_EQ(answers.asked, 1u);
}

// A file is sent whole before the plugin reads it: a helper that takes none of it is one that sends nothing.
TEST(PluginHost, AHelperThatDoesntTakeTheFileIsStoppedWhenTheUserSaysSo) {
    const HangAnswers answers({false});
    const QDir folder(pluginFolder("hang_on_load"));
    const QStringList files = folder.entryList({QStringLiteral("*.dll"), QStringLiteral("*.so")}, QDir::Files);
    ASSERT_EQ(files.size(), 1);
    const QString plugin = folder.filePath(files.front());
    QString why;
    const QString copy = io::PluginHost::copiedForHelper(plugin, io::pluginHash(plugin), &why);
    ASSERT_FALSE(copy.isEmpty()) << qPrintable(why);

    const QByteArray file(16 << 20, 'x');  // far more than a pipe or a socket holds
    doodlebold_read_host host{};
    host.struct_size = sizeof host;
    host.data = reinterpret_cast<const std::uint8_t*>(file.constData());
    host.size = std::size_t(file.size());
    EXPECT_EQ(io::PluginHost(copy, QStringLiteral("Misbehaving")).read(0, &host), io::PluginHost::kStopped);
    EXPECT_EQ(answers.asked, 1u);
}

// What breaks the messages is no reason to wait for the helper to end: it may never do so.
TEST(PluginHost, APluginThatBreaksTheMessagesAndRunsOnFailsTheCall) {
    const auto registry = registryWith("babble");
    QTemporaryDir dir;
    const auto loaded = io::loadFile(fileWith(dir, "anything"), *registry);
    ASSERT_FALSE(loaded.ok());
    EXPECT_EQ(loaded.error().kind, FileError::Kind::PluginFailed);
    EXPECT_TRUE(loaded.error().detail.contains(QStringLiteral("protocol"))) << qPrintable(loaded.error().describe());
}

// The helper may read nothing of the user's: on Windows the AppContainer refuses the file, on Linux seccomp ends the helper at the
// attempt. Run in Doodlebold, the plugin would have opened it.
TEST(PluginHost, APluginCantOpenTheUsersFiles) {
    QTemporaryDir dir;
    const QString secret = dir.filePath(QStringLiteral("secret.txt"));
    QFile f(secret);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("the user's own");
    f.close();
    const auto registry = registryWith("pry");
    const auto loaded = io::loadFile(fileWith(dir, QDir::toNativeSeparators(secret).toLocal8Bit()), *registry);
#ifdef Q_OS_WIN
    ASSERT_TRUE(loaded.ok()) << qPrintable(loaded.error().describe());
    EXPECT_EQ(loaded.value().notes, QStringList{QStringLiteral("refused")});
#else
    ASSERT_FALSE(loaded.ok()) << "the helper was let open the file: " << qPrintable(loaded.value().notes.join(QLatin1Char(' ')));
    EXPECT_EQ(loaded.error().kind, FileError::Kind::PluginFailed);
    EXPECT_TRUE(loaded.error().detail.contains(QStringLiteral("restrictions"))) << qPrintable(loaded.error().describe());
#endif
}

namespace {

// Set for this program started again as the Doodlebold a helper outlives (AHelperStuckInALoopEndsWithDoodlebold).
const char* const kHelperParentVariable = "DOODLEBOLD_TEST_HELPER_PARENT";
// How long that Doodlebold may take to start its helper and have the plugin in its loop, in ms: generous for the sanitizer builds.
constexpr int kParentReadyMs = 60000;
// How long the plugin is given to be in its loop before the Doodlebold says it's ready, in ms.
constexpr int kIntoTheLoopMs = 500;
// How long a helper may take to be gone once its Doodlebold has ended, in ms: it is killed at once; this allows for a busy machine.
constexpr int kHelperGoneMs = 5000;
// How often the test looks whether the helper is gone, in ms.
constexpr int kLookEveryMs = 10;

QString thisProgram() {
#ifdef _WIN32
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return QString::fromWCharArray(path);
#else
    return QFile::symLinkTarget(QStringLiteral("/proc/self/exe"));
#endif
}

// The processes `parent` started.
std::vector<qint64> childrenOf(qint64 parent) {
    std::vector<qint64> children;
#ifdef _WIN32
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    // A console program started without a console of its own gets Windows' console host as a child too: not a helper.
    for (BOOL more = Process32FirstW(all, &entry); more; more = Process32NextW(all, &entry))
        if (entry.th32ParentProcessID == DWORD(parent) && _wcsicmp(entry.szExeFile, L"conhost.exe") != 0)
            children.push_back(entry.th32ProcessID);
    CloseHandle(all);
#else
    for (const QString& name : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        QFile stat(QStringLiteral("/proc/%1/stat").arg(name));
        if (!stat.open(QIODevice::ReadOnly))
            continue;
        // "pid (name) state ppid ...": the name may hold spaces, so the fields are counted from its closing bracket.
        const QByteArray line = stat.readAll();
        const QList<QByteArray> after = line.mid(line.lastIndexOf(')') + 2).split(' ');
        if (after.size() > 1 && after[1].toLongLong() == parent)
            children.push_back(name.toLongLong());
    }
#endif
    return children;
}

bool goneWithin(qint64 pid, int ms) {
#ifdef _WIN32
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, DWORD(pid));
    if (!process)
        return true;
    const bool ended = WaitForSingleObject(process, DWORD(ms)) == WAIT_OBJECT_0;
    CloseHandle(process);
    return ended;
#else
    for (int waited = 0; waited <= ms; waited += kLookEveryMs) {
        QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
        if (!stat.open(QIODevice::ReadOnly))
            return true;
        const QByteArray line = stat.readAll();
        if (line.mid(line.lastIndexOf(')') + 2, 1) == "Z")  // ended, not yet reaped by whoever took it over
            return true;
        QThread::msleep(kLookEveryMs);
    }
    return false;
#endif
}

}

namespace {

// The Doodlebold of AHelperStuckInALoopEndsWithDoodlebold, when this program is started again as it (kHelperParentVariable): a
// plugin's read stuck in its loop, then it waits to be ended. Set up before any test, it never lets one run. Not a test of its own,
// so no other run lists it, skipped.
class StandInDoodlebold : public testing::Environment {
public:
    void SetUp() override {
        if (!qEnvironmentVariableIsSet(kHelperParentVariable))
            return;
        const auto registry = registryWith("hang");
        QTemporaryDir dir;
        const QString path = fileWith(dir, "anything");
        std::thread([&] { io::loadFile(path, *registry); }).detach();  // never returns: the user is never asked, so it waits on
        QThread::msleep(kIntoTheLoopMs);
        std::puts("ready");
        std::fflush(stdout);
        for (;;)
            QThread::msleep(kIntoTheLoopMs);
    }
};

[[maybe_unused]] testing::Environment* const kStandIn = testing::AddGlobalTestEnvironment(new StandInDoodlebold);

// The test the stand-in is started with: gtest sets its environments up only when a test is to run. Any one would do.
const char* const kStandInFilter = "--gtest_filter=PluginHost.AHelperOutlivesTheThreadThatStartedIt";

}

// A helper stuck in a plugin's loop ends with Doodlebold, even when Doodlebold is killed: it doesn't run on by itself.
TEST(PluginHost, AHelperStuckInALoopEndsWithDoodlebold) {
    QProcess doodlebold;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(kHelperParentVariable), QStringLiteral("1"));
    doodlebold.setProcessEnvironment(environment);
    doodlebold.start(thisProgram(), {QString::fromLatin1(kStandInFilter)});
    ASSERT_TRUE(doodlebold.waitForStarted(kParentReadyMs));
    QByteArray said;
    while (!said.contains("ready") && doodlebold.waitForReadyRead(kParentReadyMs))
        said += doodlebold.readAllStandardOutput();
    ASSERT_TRUE(said.contains("ready")) << said.constData();
    const std::vector<qint64> helpers = childrenOf(doodlebold.processId());
    ASSERT_EQ(helpers.size(), 1u);
    doodlebold.kill();
    doodlebold.waitForFinished(kParentReadyMs);
    EXPECT_TRUE(goneWithin(helpers.front(), kHelperGoneMs)) << "the helper runs on without its Doodlebold";
}

// A helper ends with Doodlebold, not with the thread that started it: the threads that ask for one come and go.
TEST(PluginHost, AHelperOutlivesTheThreadThatStartedIt) {
    const QDir folder(pluginFolder("crash"));
    const QStringList files = folder.entryList({QStringLiteral("*.dll"), QStringLiteral("*.so")}, QDir::Files);
    ASSERT_EQ(files.size(), 1);
    const QString plugin = folder.filePath(files.front());
    QString why;
    const QString copy = io::PluginHost::copiedForHelper(plugin, io::pluginHash(plugin), &why);
    ASSERT_FALSE(copy.isEmpty()) << qPrintable(why);
    io::PluginHost host(copy, QStringLiteral("Misbehaving"));
    std::thread([&] { EXPECT_TRUE(host.describe().ok()); }).join();
    QThread::msleep(kIntoTheLoopMs);  // time for a helper ended with that thread to be gone
    const auto again = host.describe();
    EXPECT_TRUE(again.ok()) << qPrintable(again.ok() ? QString() : again.error());
}
