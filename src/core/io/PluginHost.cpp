#include "core/io/PluginHost.h"

#include "core/io/DocumentFormat.h"
#include "core/io/PluginLoader.h"
#include "core/paint/StrokeMemory.h"
#include "plugin_host/PluginHostProtocol.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QThread>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <string>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <knownfolders.h>
#include <sddl.h>
#include <shlobj.h>
#include <userenv.h>
#else
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace doodlebold::io {

namespace pp = plugin_host;

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("PluginHost", text);
}

// A helper waits this long with nothing to do before it ends (doodlebold-plugin-host's kIdleExitMs, 60 s). One idle nearly that
// long is replaced before it's used, so a call never meets a helper as it ends.
constexpr std::chrono::milliseconds kReplaceIdleAfter{55000};

// How often a waiting call looks for the helper's answer, in ms: short beside the hang time, and a wait costs no work.
constexpr int kWaitSliceMs = 100;

// How long a wait for the helper only yields before it sleeps, in ms: a reply to a callback usually comes within it.
[[maybe_unused]] constexpr int kSpinMs = 2;

// How long a helper whose messages have broken off may take to be gone, in ms: a crashed one is within a few, and one still there
// after this runs on and is stopped. It only decides whether the error can say how the helper ended.
constexpr int kEndingMs = 2000;

#ifdef _WIN32
// What the pipe to the helper holds, in bytes, and how much of it is filled at a time. A pipe that doesn't wait takes a piece only
// when it has room for all of it, so a piece is a part of what it holds: the helper empties the rest meanwhile. Opening a 91 MB
// file takes 0.3 s with these, as it does with writes that wait; a pipe of 64 KiB took 0.6 s, and one of 4 MiB gained nothing.
constexpr DWORD kPipeBytes = 1u << 20;
constexpr DWORD kPipePieceBytes = kPipeBytes / 4;
#endif

// The hang time, in seconds: a helper silent this long, the user is asked to wait or stop it.
constexpr int kDefaultHangSeconds = 15;

std::mutex& configMutex() {
    static std::mutex m;
    return m;
}

std::function<bool(const QString&)>& hangHandler() {
    static std::function<bool(const QString&)> handler = [](const QString&) { return true; };
    return handler;
}

QString& helperOverride() {
    static QString path;
    return path;
}

QString helperFileName() {
#ifdef _WIN32
    return QStringLiteral("doodlebold-plugin-host.exe");
#else
    return QStringLiteral("doodlebold-plugin-host");
#endif
}

QByteArray bytesOf(const pp::Bytes& b) {
    return QByteArray(reinterpret_cast<const char*>(b.data().data()), qsizetype(b.data().size()));
}

pp::Bytes messageOf(const QByteArray& body) {
    return pp::Bytes(std::vector<std::uint8_t>(body.begin(), body.end()));
}

#ifdef _WIN32

// The AppContainer every helper runs in: made once for the user, kept by Windows.
constexpr wchar_t kContainerName[] = L"Doodlebold.PluginHost";

// Held while the container is looked for and made, across every Doodlebold the user runs: two that make it at once can undo each
// other's. How long one waits for it, in ms: making it takes well under a second, and a wait without limit could keep Doodlebold from
// starting.
constexpr wchar_t kContainerLockName[] = L"Doodlebold.PluginHost.Making";
constexpr DWORD kContainerLockMs = 10000;

struct Container {
    PSID sid = nullptr;
    QString folder;  // its own folder, the one place outside the system it may read
    QString why;     // why it couldn't be made
};

// The container's own folder, empty until it is there: Windows knows its path before it has made it.
QString containerFolder(PSID sid) {
    QString out;
    LPWSTR sidText = nullptr;
    PWSTR folder = nullptr;
    if (ConvertSidToStringSidW(sid, &sidText) && SUCCEEDED(GetAppContainerFolderPath(sidText, &folder)))
        out = QDir::fromNativeSeparators(QString::fromWCharArray(folder));
    if (sidText)
        LocalFree(sidText);
    if (folder)
        CoTaskMemFree(folder);
    return QFileInfo(out).isDir() ? out : QString();
}

Container makeContainer() {
    Container c;
    HRESULT result = DeriveAppContainerSidFromAppContainerName(kContainerName, &c.sid);
    if (SUCCEEDED(result))
        c.folder = containerFolder(c.sid);
    if (SUCCEEDED(result) && c.folder.isEmpty()) {
        PSID sid = nullptr;
        result = CreateAppContainerProfile(kContainerName, L"Doodlebold plugin host",
                                           L"Runs Doodlebold's format plugins apart from Doodlebold", nullptr, 0, &sid);
        if (sid)
            FreeSid(sid);
        c.folder = containerFolder(c.sid);
    }
    if (c.folder.isEmpty())
        c.why = tr("this Windows can't make an AppContainer, which keeps a plugin from the network and from your files (0x%1)")
                    .arg(quint32(result), 8, 16, QLatin1Char('0'));
    return c;
}

const Container& container() {
    static const Container made = [] {
        const HANDLE lock = CreateMutexW(nullptr, FALSE, kContainerLockName);
        const DWORD waited = lock ? WaitForSingleObject(lock, kContainerLockMs) : WAIT_FAILED;
        const Container c = makeContainer();
        if (waited == WAIT_OBJECT_0 || waited == WAIT_ABANDONED)
            ReleaseMutex(lock);
        if (lock)
            CloseHandle(lock);
        return c;
    }();
    return made;
}

std::wstring quoted(const QString& s) {
    return L"\"" + QDir::toNativeSeparators(s).toStdWString() + L"\"";
}

#endif

// Where the approved copies of plugins go, which only Doodlebold writes: the AppContainer's folder on Windows, the one the helper
// may read.
QString copyFolder(QString* why) {
#ifdef _WIN32
    const Container& c = container();
    if (!c.why.isEmpty()) {
        *why = c.why;
        return {};
    }
    return c.folder + QStringLiteral("/plugins");
#else
    (void)why;
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/plugin-cache");
#endif
}

// Whether `copy` holds the contents of `file`, whose hash is `hash`, made so if it doesn't yet. Another Doodlebold may be making the
// same copy or running it: each makes its own beside it and puts that in place whole, and one already in place is left alone.
bool tryCopy(const QString& file, const QString& hash, const QString& copy) {
    const QString there = pluginHash(copy);
    if (there == hash)
        return true;
    if (!there.isEmpty())
        QFile::remove(copy);
    QDir().mkpath(QFileInfo(copy).path());
    const QString own = copy + QLatin1Char('.') + QString::number(QCoreApplication::applicationPid());
    QFile::remove(own);
    if (QFile::copy(file, own) && pluginHash(own) == hash) {
#ifdef _WIN32
        MoveFileW(QDir::toNativeSeparators(own).toStdWString().c_str(), QDir::toNativeSeparators(copy).toStdWString().c_str());
#else
        std::rename(QFile::encodeName(own).constData(), QFile::encodeName(copy).constData());
#endif
    }
    QFile::remove(own);
    return pluginHash(copy) == hash;
}

// How often a copy is tried, and the wait between two tries in ms. Windows refuses a file that another Doodlebold or a virus scanner
// holds just then, as each does with a new one for a moment: without a second try, 1 of 250 starts side by side failed.
constexpr int kCopyTries = 5;
constexpr int kCopyRetryMs = 50;

bool haveCopy(const QString& file, const QString& hash, const QString& copy) {
    static std::mutex one;  // two threads of this process would make theirs under the same name
    const std::scoped_lock lock(one);
    for (int tries = 0; tries < kCopyTries && !hash.isEmpty(); ++tries) {
        if (tries > 0)
            QThread::msleep(kCopyRetryMs);
        if (tryCopy(file, hash, copy))
            return true;
    }
    return false;
}

}

// ---- The helper's process ----

class PluginHost::Process {
public:
    static std::unique_ptr<Process> start(const QString& plugin, QString* why);
    Process() = default;
    ~Process() { kill(); }
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // Bytes written, 0 when the helper made room for none within `ms`, -1 when it has ended.
    qint64 writeSome(const char* data, std::size_t size, int ms);
    // Bytes read, 0 when none came within `ms`, -1 when the helper has ended.
    qint64 readSome(char* data, std::size_t size, int ms);
    void kill();
    // Why it ended: plainly, a crash, or a call its restrictions refused. One that runs on without its messages is ended here.
    QString endReason();

    bool stoppedByUser = false;
    std::chrono::steady_clock::time_point lastUse = std::chrono::steady_clock::now();

private:
#ifdef _WIN32
    HANDLE m_process = nullptr, m_toHelper = nullptr, m_fromHelper = nullptr;
#else
    pid_t m_pid = -1;
    int m_socket = -1;
    int m_status = 0;
    bool m_reaped = false;
#endif
};

#ifdef _WIN32

namespace {

// The job every helper is put in. Windows closes Doodlebold's handle to it when Doodlebold ends, however it ends, and then ends
// every helper in it: one stuck in a plugin's loop would otherwise run on. Null when it can't be made.
HANDLE helperJob() {
    static const HANDLE job = [] {
        HANDLE made = CreateJobObjectW(nullptr, nullptr);  // not inherited: the helpers get no handle to it
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (made && !SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
            CloseHandle(made);
            made = nullptr;
        }
        return made;
    }();
    return job;
}

}

std::unique_ptr<PluginHost::Process> PluginHost::Process::start(const QString& plugin, QString* why) {
    const Container& c = container();
    if (!c.why.isEmpty()) {
        *why = c.why;
        return nullptr;
    }
    // The helper itself goes where the AppContainer may run it; it needs no library beside it (it is linked statically). Each version
    // has a folder of its own, as one that runs can't be replaced.
    const QString hash = pluginHash(helperPath());
    const QString helper = c.folder + QStringLiteral("/helpers/") + hash + QLatin1Char('/') + helperFileName();
    if (!haveCopy(helperPath(), hash, helper)) {
        *why = tr("the plugin helper can't be put where it may run (%1)").arg(QDir::toNativeSeparators(helper));
        return nullptr;
    }
    SECURITY_ATTRIBUTES inherited{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childIn = nullptr, toChild = nullptr, fromChild = nullptr, childOut = nullptr;
    // Doodlebold's writes don't wait for a helper that reads nothing, so the user can be asked about it.
    DWORD withoutWaiting = PIPE_NOWAIT;
    if (!CreatePipe(&childIn, &toChild, &inherited, kPipeBytes) || !CreatePipe(&fromChild, &childOut, &inherited, 0) ||
        !SetNamedPipeHandleState(toChild, &withoutWaiting, nullptr, nullptr)) {
        *why = tr("the plugin helper's pipes can't be made");
        return nullptr;
    }
    SetHandleInformation(toChild, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(fromChild, HANDLE_FLAG_INHERIT, 0);
    // The helper's standard streams, from its start: the messages have handles of their own. Windows' C library is loaded with the
    // system's libraries before any of the helper's code runs, and a plugin shares it, so what the plugin prints goes wherever
    // standard output was then. Opened here, as not every Windows lets a process in an AppContainer open the null device.
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);

    SIZE_T listSize = 0;
    InitializeProcThreadAttributeList(nullptr, 2, 0, &listSize);
    std::vector<char> listBytes(listSize);
    auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(listBytes.data());
    SECURITY_CAPABILITIES capabilities{};
    capabilities.AppContainerSid = c.sid;  // and no capability: no network, no library, no device
    HANDLE inheritOnly[] = {childIn, childOut, nul};
    const bool listed = InitializeProcThreadAttributeList(list, 2, 0, &listSize) &&
                        UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities,
                                                  sizeof capabilities, nullptr, nullptr) &&
                        UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inheritOnly, sizeof inheritOnly, nullptr,
                                                  nullptr);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdInput = start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = nul;
    start.lpAttributeList = list;
    const auto number = [](HANDLE h) { return std::to_wstring(reinterpret_cast<std::uintptr_t>(h)); };
    std::wstring command = quoted(helper) + L" " + quoted(plugin) + L" " + std::to_wstring(std::max<std::int64_t>(0, stroke_memory::allowedBytes())) +
                           L" " + number(childIn) + L" " + number(childOut);
    const std::wstring workingFolder = QDir::toNativeSeparators(c.folder).toStdWString();
    // Its own environment, of only what Windows needs to start a process in an AppContainer: the helper needs nothing of the user's.
    // Windows points LOCALAPPDATA and the temporary folders into the container's own, and without them CreateProcess fails with
    // error 203 (ERROR_ENVVAR_NOT_FOUND). They come from the system, not Doodlebold's environment, which may lack them.
    const auto knownFolder = [](REFKNOWNFOLDERID id) {
        PWSTR path = nullptr;
        std::wstring out;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path)))
            out = path;
        CoTaskMemFree(path);
        return out;
    };
    wchar_t system[MAX_PATH] = {};
    GetSystemWindowsDirectoryW(system, MAX_PATH);
    const std::wstring root = system, temporary = QDir::toNativeSeparators(c.folder).toStdWString();
    std::wstring environment;
    for (const auto& [name, value] :
         {std::pair<std::wstring, std::wstring>{L"SystemRoot", root}, {L"windir", root}, {L"LOCALAPPDATA", knownFolder(FOLDERID_LocalAppData)},
          {L"USERPROFILE", knownFolder(FOLDERID_Profile)}, {L"TEMP", temporary}, {L"TMP", temporary}})
        environment += name + L"=" + value + L'\0';
    environment += L'\0';
    PROCESS_INFORMATION started{};
    const DWORD listError = listed ? 0 : GetLastError();
    // Started suspended, so it runs none of the plugin's code before it is in the job that ends it with Doodlebold.
    const bool ok = listed && CreateProcessW(QDir::toNativeSeparators(helper).toStdWString().c_str(), command.data(), nullptr, nullptr,
                                             TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                             environment.data(), workingFolder.c_str(), &start.StartupInfo, &started);
    const DWORD error = ok ? 0 : listed ? GetLastError() : listError;
    if (listed)
        DeleteProcThreadAttributeList(list);
    CloseHandle(childIn);
    CloseHandle(childOut);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!ok) {
        CloseHandle(toChild);
        CloseHandle(fromChild);
        *why = listed ? tr("the plugin helper can't be started in its AppContainer (error %1)").arg(error)
                      : tr("the plugin helper's AppContainer can't be set up for it (error %1)").arg(error);
        return nullptr;
    }
    if (!helperJob() || !AssignProcessToJobObject(helperJob(), started.hProcess)) {
        const DWORD jobError = GetLastError();
        TerminateProcess(started.hProcess, 1);
        WaitForSingleObject(started.hProcess, INFINITE);
        for (HANDLE h : {started.hThread, started.hProcess, toChild, fromChild})
            CloseHandle(h);
        *why = tr("the plugin helper can't be made to end with Doodlebold (error %1)").arg(jobError);
        return nullptr;
    }
    ResumeThread(started.hThread);
    CloseHandle(started.hThread);
    auto p = std::unique_ptr<Process>(new Process);
    p->m_process = started.hProcess;
    p->m_toHelper = toChild;
    p->m_fromHelper = fromChild;
    return p;
}

namespace {

// A quick answer is met at once; past that the wait sleeps, as Sleep(1) lasts the system's tick (about 15 ms).
void waitALittle(const QElapsedTimer& sinceTheWaitBegan) {
    if (sinceTheWaitBegan.elapsed() < kSpinMs)
        SwitchToThread();
    else
        Sleep(1);
}

}

qint64 PluginHost::Process::writeSome(const char* data, std::size_t size, int ms) {
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        DWORD put = 0;
        if (!WriteFile(m_toHelper, data, static_cast<DWORD>(std::min<std::size_t>(size, kPipePieceBytes)), &put, nullptr))
            return -1;
        if (put > 0 || clock.elapsed() >= ms)
            return put;
        waitALittle(clock);
    }
}

qint64 PluginHost::Process::readSome(char* data, std::size_t size, int ms) {
    QElapsedTimer clock;
    clock.start();
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(m_fromHelper, nullptr, 0, nullptr, &available, nullptr))
            return -1;
        if (available > 0) {
            DWORD got = 0;
            if (!ReadFile(m_fromHelper, data, static_cast<DWORD>(std::min<std::size_t>(size, available)), &got, nullptr) || got == 0)
                return -1;
            return got;
        }
        if (clock.elapsed() >= ms)
            return 0;
        waitALittle(clock);
    }
}

void PluginHost::Process::kill() {
    if (m_process) {
        TerminateProcess(m_process, 1);
        WaitForSingleObject(m_process, INFINITE);
    }
    for (HANDLE* h : {&m_toHelper, &m_fromHelper, &m_process})
        if (*h) {
            CloseHandle(*h);
            *h = nullptr;
        }
}

QString PluginHost::Process::endReason() {
    if (stoppedByUser)
        return tr("you stopped it");
    if (WaitForSingleObject(m_process, kEndingMs) != WAIT_OBJECT_0) {
        kill();
        return tr("its helper broke its protocol");
    }
    DWORD code = 0;
    GetExitCodeProcess(m_process, &code);
    if (code == 0)
        return tr("it ended");
    if (code >= 0xC0000000u)
        return tr("it crashed, 0x%1").arg(quint32(code), 8, 16, QLatin1Char('0'));
    return tr("it ended with code %1").arg(code);
}

#else

namespace {

// Runs `forkHere` on the one thread every helper is forked from, which lives as long as Doodlebold. A helper is ended when the
// thread that forked it ends (PR_SET_PDEATHSIG follows that thread, not the process), and the threads that ask for a helper come
// and go: a pool's idle thread ends while its helper still has work.
pid_t onTheForkingThread(const std::function<pid_t()>& forkHere) {
    struct Queue {
        std::mutex mutex;
        std::condition_variable added;
        std::deque<std::packaged_task<pid_t()>> tasks;
    };
    static Queue* const queue = [] {
        auto* q = new Queue;  // never freed: its thread waits on it until the process ends, past static destruction
        std::thread([q] {
            for (;;) {
                std::unique_lock lock(q->mutex);
                q->added.wait(lock, [q] { return !q->tasks.empty(); });
                std::packaged_task<pid_t()> task = std::move(q->tasks.front());
                q->tasks.pop_front();
                lock.unlock();
                task();
            }
        }).detach();
        return q;
    }();
    std::packaged_task<pid_t()> task(forkHere);
    std::future<pid_t> forked = task.get_future();
    {
        const std::scoped_lock lock(queue->mutex);
        queue->tasks.push_back(std::move(task));
    }
    queue->added.notify_one();
    return forked.get();
}

}

std::unique_ptr<PluginHost::Process> PluginHost::Process::start(const QString& plugin, QString* why) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
        *why = tr("the plugin helper's connection can't be made");
        return nullptr;
    }
    // Everything the child needs, made before fork: after it only calls a signal handler may make are safe.
    const QByteArray helper = QFile::encodeName(helperPath());
    const QByteArray pluginArg = QFile::encodeName(plugin);
    const QByteArray memory = QByteArray::number(qint64(std::max<std::int64_t>(0, stroke_memory::allowedBytes())));
    char* const argv[] = {const_cast<char*>(helper.constData()), const_cast<char*>(pluginArg.constData()), const_cast<char*>(memory.constData()),
                          nullptr};
    const long openMax = sysconf(_SC_OPEN_MAX);
    const pid_t doodlebold = getpid();
    const pid_t pid = onTheForkingThread([&] {
        const pid_t forked = fork();
        if (forked != 0)
            return forked;
        // Ended with Doodlebold, however it ends: a helper stuck in a plugin's loop would otherwise run on. A Doodlebold already gone
        // by now would never end it.
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() != doodlebold)
            _exit(127);
        dup2(pair[1], 0);
        dup2(pair[1], 1);
        const int null = open("/dev/null", O_WRONLY);
        if (null >= 0)
            dup2(null, 2);
        for (long fd = 3; fd < openMax; ++fd)
            close(static_cast<int>(fd));
        execv(argv[0], argv);
        _exit(127);
    });
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        *why = tr("the plugin helper can't be started");
        return nullptr;
    }
    auto p = std::unique_ptr<Process>(new Process);
    p->m_pid = pid;
    p->m_socket = pair[0];
    return p;
}

qint64 PluginHost::Process::writeSome(const char* data, std::size_t size, int ms) {
    pollfd out{m_socket, POLLOUT, 0};
    const int ready = ::poll(&out, 1, ms);
    if (ready == 0)
        return 0;
    const ssize_t put = ready > 0 ? ::send(m_socket, data, size, MSG_NOSIGNAL | MSG_DONTWAIT) : -1;
    return put > 0 ? put : -1;
}

qint64 PluginHost::Process::readSome(char* data, std::size_t size, int ms) {
    pollfd in{m_socket, POLLIN, 0};
    const int ready = ::poll(&in, 1, ms);
    if (ready == 0)
        return 0;
    const ssize_t got = ready > 0 ? ::recv(m_socket, data, size, 0) : -1;
    return got > 0 ? got : -1;
}

void PluginHost::Process::kill() {
    if (m_pid > 0 && !m_reaped) {
        ::kill(m_pid, SIGKILL);
        waitpid(m_pid, &m_status, 0);
        m_reaped = true;
    }
    if (m_socket >= 0) {
        close(m_socket);
        m_socket = -1;
    }
}

QString PluginHost::Process::endReason() {
    if (stoppedByUser)
        return tr("you stopped it");
    for (int waited = 0; !m_reaped; ++waited) {
        m_reaped = waitpid(m_pid, &m_status, WNOHANG) != 0;
        if (!m_reaped && waited >= kEndingMs) {
            kill();
            return tr("its helper broke its protocol");
        }
        if (!m_reaped)
            ::poll(nullptr, 0, 1);  // 1 ms, what the count is in
    }
    if (WIFSIGNALED(m_status))
        return WTERMSIG(m_status) == SIGSYS ? tr("it tried something its restrictions don't allow")
                                             : tr("it crashed, signal %1").arg(WTERMSIG(m_status));
    if (WIFEXITED(m_status) && WEXITSTATUS(m_status) == 127)
        return tr("the plugin helper couldn't be run");
    return WIFEXITED(m_status) && WEXITSTATUS(m_status) == 0 ? tr("it ended") : tr("it ended with code %1").arg(WEXITSTATUS(m_status));
}

#endif

// ---- Configuration ----

void PluginHost::setHangHandler(std::function<bool(const QString&)> keepWaiting) {
    const std::scoped_lock lock(configMutex());
    hangHandler() = std::move(keepWaiting);
}

std::atomic<int>& PluginHost::hangSeconds() {
    static std::atomic<int> seconds{kDefaultHangSeconds};
    return seconds;
}

QString PluginHost::helperPath() {
    const std::scoped_lock lock(configMutex());
    if (!helperOverride().isEmpty())
        return helperOverride();
    return QDir(QCoreApplication::applicationDirPath()).filePath(helperFileName());
}

void PluginHost::setHelperPath(const QString& path) {
    const std::scoped_lock lock(configMutex());
    helperOverride() = path;
}

QString PluginHost::copiedForHelper(const QString& plugin, const QString& hash, QString* why) {
    const QString folder = copyFolder(why);
    if (folder.isEmpty())
        return {};
    const QString copy = QDir(folder).filePath(hash + QLatin1Char('.') + QFileInfo(plugin).suffix());
    if (haveCopy(plugin, hash, copy))
        return copy;
    *why = tr("it changed while it was being copied, or can't be copied");
    return {};
}

// ---- Calls ----

PluginHost::PluginHost(QString plugin, QString label) : m_plugin(std::move(plugin)), m_label(std::move(label)) {}

PluginHost::~PluginHost() {
    if (m_process) {
        const pp::Header quit{static_cast<std::uint32_t>(pp::Message::Quit), 0};
        m_process->writeSome(reinterpret_cast<const char*>(&quit), sizeof quit, 0);
    }
}

bool PluginHost::ensureRunning(QString* why) {
    if (m_process && std::chrono::steady_clock::now() - m_process->lastUse > kReplaceIdleAfter)
        m_process.reset();
    if (!m_process)
        m_process = Process::start(m_plugin, why);
    return m_process != nullptr;
}

QString PluginHost::whyItEnded() {
    std::uint32_t type = 0;
    QByteArray body;
    if (receive(type, body) == Wait::Got && type == std::uint32_t(pp::Message::Failed))
        if (const auto text = messageOf(body).getText())
            return QString::fromStdString(*text);
    return m_process->endReason();
}

template <typename Some>
PluginHost::Wait PluginHost::moveAll(std::size_t size, Some some) {
    if (m_process->stoppedByUser)
        return Wait::Stopped;
    QElapsedTimer quiet;
    quiet.start();
    for (std::size_t done = 0; done < size;) {
        const qint64 moved = some(done);
        if (moved < 0)
            return Wait::Ended;
        done += std::size_t(moved);
        if (moved > 0) {
            quiet.restart();
        } else if (quiet.elapsed() >= qint64(hangSeconds().load()) * 1000) {
            std::function<bool(const QString&)> keepWaiting;
            {
                const std::scoped_lock lock(configMutex());
                keepWaiting = hangHandler();
            }
            // Cancelled, nobody waits for the answer: the user has said it isn't wanted, and isn't asked again.
            const bool cancelled = m_cancelled && m_cancelled->load();
            if (cancelled || !keepWaiting(m_label)) {
                m_process->kill();
                m_process->stoppedByUser = true;
                return Wait::Stopped;
            }
            quiet.restart();
        }
    }
    return Wait::Got;
}

bool PluginHost::send(std::uint32_t type, const QByteArray& body) {
    const auto writeExact = [this](const char* data, std::size_t size) {
        return moveAll(size, [&](std::size_t done) { return m_process->writeSome(data + done, size - done, kWaitSliceMs); }) == Wait::Got;
    };
    const pp::Header h{type, std::uint64_t(body.size())};
    return writeExact(reinterpret_cast<const char*>(&h), sizeof h) && writeExact(body.constData(), std::size_t(body.size()));
}

PluginHost::Wait PluginHost::receive(std::uint32_t& type, QByteArray& body) {
    const auto readExact = [this](char* data, std::size_t size) {
        return moveAll(size, [&](std::size_t done) { return m_process->readSome(data + done, size - done, kWaitSliceMs); });
    };
    pp::Header h{};
    if (const Wait w = readExact(reinterpret_cast<char*>(&h), sizeof h); w != Wait::Got)
        return w;
    if (h.length > pp::kMostMessageBytes)
        return Wait::Ended;
    body = QByteArray(qsizetype(h.length), Qt::Uninitialized);
    if (const Wait w = readExact(body.data(), std::size_t(h.length)); w != Wait::Got)
        return w;
    type = h.type;
    m_process->lastUse = std::chrono::steady_clock::now();
    return Wait::Got;
}

int PluginHost::stopped(void* context, void (*setError)(void*, const char*), const QString& why) {
    m_lastEnd = why;
    m_process.reset();
    if (setError)
        setError(context, why.toUtf8().constData());
    return kStopped;
}

namespace {

QString textFrom(const std::optional<std::string>& text) {
    return QString::fromStdString(*text);
}

// A setting as putSetting (PluginHostMain.cpp) wrote it; none when the message is broken.
std::optional<PluginHost::Setting> settingFrom(pp::Bytes& b) {
    PluginHost::Setting s;
    const auto size = b.get<std::uint32_t>();
    if (!size)
        return std::nullopt;
    s.structSize = *size;
    if (s.structSize < sizeof(doodlebold_setting))
        return s;
    const auto kind = b.get<std::int32_t>();
    const auto label = b.getText();
    const auto minimum = b.get<double>(), maximum = b.get<double>(), start = b.get<double>();
    const auto decimals = b.get<std::int32_t>();
    const auto suffix = b.getText(), choices = b.getText();
    if (!kind || !label || !minimum || !maximum || !start || !decimals || !suffix || !choices)
        return std::nullopt;
    s.kind = *kind;
    s.label = textFrom(label);
    s.minimum = *minimum, s.maximum = *maximum, s.start = *start;
    s.decimals = *decimals;
    s.suffix = textFrom(suffix), s.choices = textFrom(choices);
    return s;
}

// A filter as putFilter (PluginHostMain.cpp) wrote it; none when the message is broken.
std::optional<PluginHost::Filter> filterFrom(pp::Bytes& b) {
    using Filter = PluginHost::Filter;
    using Setting = PluginHost::Setting;
    Filter f;
    const auto size = b.get<std::uint32_t>();
    if (!size)
        return std::nullopt;
    f.structSize = *size;
    if (f.structSize < sizeof(doodlebold_filter))
        return f;
    const auto id = b.getText(), name = b.getText(), description = b.getText();
    const auto reach = b.get<std::int32_t>();
    const auto applies = b.get<std::uint8_t>();
    const auto count = b.get<std::uint32_t>();
    const auto listed = b.get<std::uint8_t>();
    if (!id || !name || !description || !reach || !applies || !count || !listed)
        return std::nullopt;
    f.id = textFrom(id), f.name = textFrom(name), f.description = textFrom(description);
    f.reach = *reach;
    f.applies = *applies != 0;
    f.settingCount = *count;
    f.settingsListed = *listed != 0 && *count <= DOODLEBOLD_MOST_FILTER_SETTINGS;
    if (*listed != 0 && !f.settingsListed)
        return std::nullopt;  // the helper lists no more than that
    for (std::uint32_t i = 0; f.settingsListed && i < *count; ++i) {
        std::optional<Setting> setting = settingFrom(b);
        if (!setting)
            return std::nullopt;
        f.settings.push_back(std::move(*setting));
    }
    return f;
}

}

Result<PluginHost::Description, QString> PluginHost::describe() {
    using R = Result<Description, QString>;
    const std::scoped_lock lock(m_mutex);
    QString why;
    if (!ensureRunning(&why))
        return R::failure(why);
    std::uint32_t type = 0;
    QByteArray body;
    if (!send(std::uint32_t(pp::Message::Describe), {})) {
        why = whyItEnded();
        m_process.reset();
        return R::failure(why);
    }
    if (receive(type, body) != Wait::Got) {
        why = m_process->endReason();
        m_process.reset();
        return R::failure(why);
    }
    pp::Bytes b = messageOf(body);
    if (type == std::uint32_t(pp::Message::Failed)) {
        m_process.reset();
        return R::failure(QString::fromStdString(b.getText().value_or(std::string())));
    }
    Description d;
    const auto protocol = b.get<std::uint32_t>(), api = b.get<std::uint32_t>();
    const auto name = b.getText(), description = b.getText(), source = b.getText();
    const auto count = b.get<std::uint32_t>();
    if (type != std::uint32_t(pp::Message::Description) || !protocol || *protocol != pp::kProtocolVersion || !api || !name ||
        !description || !source || !count) {
        m_process.reset();
        return R::failure(tr("its helper answered with something else than its description"));
    }
    d.name = QString::fromStdString(*name);
    d.description = QString::fromStdString(*description);
    d.sourceUrl = QString::fromStdString(*source);
    d.apiVersion = *api;
    for (std::uint32_t i = 0; i < *count; ++i) {
        Format f;
        const auto size = b.get<std::uint32_t>();
        const auto id = b.getText(), formatName = b.getText(), extensions = b.getText();
        const auto flags = b.get<std::uint32_t>();
        const auto recognizes = b.get<std::uint8_t>(), reads = b.get<std::uint8_t>(), writes = b.get<std::uint8_t>();
        if (!size || !id || !formatName || !extensions || !flags || !recognizes || !reads || !writes) {
            m_process.reset();
            return R::failure(tr("its helper's description is broken"));
        }
        f.structSize = *size;
        f.id = QString::fromStdString(*id), f.name = QString::fromStdString(*formatName);
        f.extensions = QString::fromStdString(*extensions);
        f.flags = *flags;
        f.recognizes = *recognizes != 0, f.reads = *reads != 0, f.writes = *writes != 0;
        d.formats.push_back(std::move(f));
    }
    const auto filters = b.get<std::uint32_t>();
    if (!filters || *filters > pp::kMostFilters) {
        m_process.reset();
        return R::failure(tr("its helper's description is broken"));
    }
    for (std::uint32_t i = 0; i < *filters; ++i) {
        std::optional<Filter> filter = filterFrom(b);
        if (!filter) {
            m_process.reset();
            return R::failure(tr("its helper's description is broken"));
        }
        d.filters.push_back(std::move(*filter));
    }
    return d;
}

bool PluginHost::recognizes(std::uint32_t format, const QByteArray& head) {
    const std::scoped_lock lock(m_mutex);
    QString why;
    if (!ensureRunning(&why))
        return false;
    pp::Bytes b;
    b.put(format);
    b.putBytes(head.constData(), std::size_t(head.size()));
    std::uint32_t type = 0;
    QByteArray body;
    if (!send(std::uint32_t(pp::Message::Recognize), bytesOf(b)) || receive(type, body) != Wait::Got ||
        type != std::uint32_t(pp::Message::Recognized)) {
        m_process.reset();
        return false;
    }
    return messageOf(body).get<std::uint8_t>().value_or(0) != 0;
}

int PluginHost::read(std::uint32_t format, const doodlebold_read_host* host, file_limits::DecodeBudget& budget) {
    const std::scoped_lock lock(m_mutex);
    QString why;
    if (!ensureRunning(&why))
        return stopped(host->context, host->set_error, tr("(the plugin %1 can't run: %2)").arg(m_label, why));
    if (host->size > pp::kMostFileBytes) {
        host->set_error(host->context, tr("(file)").toUtf8().constData());
        return DOODLEBOLD_ERROR_TOO_LARGE;
    }
    pp::Bytes b;
    b.put(format);
    b.putBytes(host->data, host->size);
    if (!send(std::uint32_t(pp::Message::Read), bytesOf(b)))
        return stopped(host->context, host->set_error, tr("(the plugin %1 stopped: %2)").arg(m_label, whyItEnded()));
    return relayRead(host, budget);
}

namespace {

// A plane being received in bands: allocated only when its size is within the limits and the read's decode budget, which it
// holds until the layer is added, and filled only within itself. A helper may lie about a plane's size, so nothing is allocated
// for it before the budget allows.
struct IncomingPlane {
    std::vector<std::uint16_t> values;
    std::int32_t width = 0, height = 0;
    std::size_t channels = 0;
    bool refused = false;
    bool beyondBudget = false;  // refused for the budget: the read then fails, as a layer past it fails in PluginFormat

    IncomingPlane() = default;
    IncomingPlane(const IncomingPlane&) = delete;
    IncomingPlane& operator=(const IncomingPlane&) = delete;
    ~IncomingPlane() {
        if (m_budget)
            m_budget->giveBack(m_taken);
    }

    void start(std::int32_t w, std::int32_t h, std::size_t c, bool present, file_limits::DecodeBudget& budget) {
        width = w, height = h, channels = c;
        refused = present && (w <= 0 || h <= 0 || w > pp::kWidestLayer || std::int64_t{w} * h > std::int64_t{kMaxCanvasSide} * kMaxCanvasSide);
        if (!present || refused)
            return;
        const std::int64_t bytes = std::int64_t{w} * h * std::int64_t(c * sizeof(std::uint16_t));
        if (!budget.take(bytes)) {
            refused = beyondBudget = true;
            return;
        }
        m_budget = &budget, m_taken = bytes;
        values.assign(std::size_t(w) * std::size_t(h) * c, 0);
    }
    bool take(std::uint32_t first, std::uint32_t rows, const std::uint8_t* data, std::size_t size) {
        if (values.empty())
            return refused;  // a refused plane's bands are let go
        const std::size_t row = std::size_t(width) * channels;
        if (std::uint64_t(first) + rows > std::uint64_t(height) || size != rows * row * sizeof(std::uint16_t))
            return false;
        std::memcpy(values.data() + std::size_t(first) * row, data, size);
        return true;
    }

private:
    file_limits::DecodeBudget* m_budget = nullptr;
    std::int64_t m_taken = 0;
};

}

int PluginHost::relayRead(const doodlebold_read_host* host, file_limits::DecodeBudget& budget) {
    std::int32_t layers = 0;          // the layers the helper has sent
    std::int32_t beyondBudget = 0;    // the first refused for the budget, counted from 1; 0: none
    for (;;) {
        std::uint32_t type = 0;
        QByteArray body;
        const Wait w = receive(type, body);
        if (w == Wait::Stopped)
            return stopped(host->context, host->set_error, tr("(you stopped the plugin %1)").arg(m_label));
        if (w == Wait::Ended)
            return stopped(host->context, host->set_error,
                           tr("(the plugin %1 stopped while reading the file: %2)").arg(m_label, m_process->endReason()));
        pp::Bytes b = messageOf(body);
        switch (static_cast<pp::Message>(type)) {
        case pp::Message::SetCanvas: {
            const auto width = b.get<std::int32_t>(), height = b.get<std::int32_t>();
            const auto ppi = b.get<double>();
            const std::uint8_t* background = b.getBytes(4);
            if (!width || !height || !ppi || !background)
                return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
            pp::Bytes reply;
            reply.put(static_cast<std::int32_t>(host->set_canvas(host->context, *width, *height, *ppi, background)));
            send(std::uint32_t(pp::Message::Reply), bytesOf(reply));
            break;
        }
        case pp::Message::AddLayer:
        case pp::Message::AddTextLayer: {
            const bool isText = static_cast<pp::Message>(type) == pp::Message::AddTextLayer;
            doodlebold_layer layer;
            std::deque<std::string> texts;
            pp::ReceivedText text;
            if (!pp::getLayer(b, layer, texts) || (isText && !pp::getTextContent(b, text)))
                return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
            IncomingPlane pixels, mask;
            ++layers;
            pixels.start(layer.width, layer.height, 4,
                         !isText && layer.kind == DOODLEBOLD_LAYER_PIXELS && layer.width > 0 && layer.height > 0, budget);
            mask.start(layer.mask_width, layer.mask_height, 1, layer.has_mask != 0, budget);
            if ((pixels.beyondBudget || mask.beyondBudget) && beyondBudget == 0)
                beyondBudget = layers;
            for (;;) {  // the planes' bands, to an empty one
                std::uint32_t bandType = 0;
                QByteArray band;
                const Wait bw = receive(bandType, band);
                if (bw != Wait::Got)
                    return stopped(host->context, host->set_error, bw == Wait::Stopped ? tr("(you stopped the plugin %1)").arg(m_label)
                                                                                       : tr("(the plugin %1 stopped: %2)").arg(m_label, m_process->endReason()));
                if (bandType != std::uint32_t(pp::Message::LayerBand))
                    return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
                if (band.isEmpty())
                    break;
                pp::Bytes bb = messageOf(band);
                const auto plane = bb.get<std::uint8_t>();
                const auto first = bb.get<std::uint32_t>(), rows = bb.get<std::uint32_t>();
                const std::size_t size = bb.left();
                const std::uint8_t* data = bb.getBytes(size);
                IncomingPlane* into = !plane ? nullptr : *plane == std::uint8_t(pp::Plane::Pixels) ? &pixels : *plane == std::uint8_t(pp::Plane::Mask) ? &mask : nullptr;
                if (!into || !first || !rows || !into->take(*first, *rows, data, size))
                    return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
            }
            std::int32_t added = -1;
            if (!pixels.refused && !mask.refused) {
                layer.pixels = pixels.values.empty() ? nullptr : pixels.values.data();
                layer.stride = std::size_t(layer.width) * 4 * sizeof(std::uint16_t);
                layer.mask = mask.values.empty() ? nullptr : mask.values.data();
                layer.mask_stride = std::size_t(layer.mask_width) * sizeof(std::uint16_t);
                if (!isText)
                    added = host->add_layer(host->context, &layer);
                else if (host->add_text_layer)
                    added = host->add_text_layer(host->context, &layer, &text.text);
            }
            pp::Bytes reply;
            reply.put(added);
            send(std::uint32_t(pp::Message::Reply), bytesOf(reply));
            break;
        }
        case pp::Message::Note:
            host->note(host->context, b.getText().value_or(std::string()).c_str());
            break;
        case pp::Message::SetError:
            host->set_error(host->context, b.getText().value_or(std::string()).c_str());
            break;
        case pp::Message::ReadDone:
            if (beyondBudget != 0) {
                host->set_error(host->context, tr("(layer %1)").arg(beyondBudget).toUtf8().constData());
                return DOODLEBOLD_ERROR_TOO_LARGE;
            }
            return b.get<std::int32_t>().value_or(DOODLEBOLD_ERROR_CORRUPT);
        case pp::Message::Failed:
            return stopped(host->context, host->set_error,
                           tr("(the plugin %1 can't run: %2)").arg(m_label, QString::fromStdString(b.getText().value_or(std::string()))));
        default: return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
        }
    }
}

int PluginHost::write(std::uint32_t format, const doodlebold_write_host* host) {
    const std::scoped_lock lock(m_mutex);
    QString why;
    if (!ensureRunning(&why))
        return stopped(host->context, host->set_error, tr("(the plugin %1 can't run: %2)").arg(m_label, why));
    pp::Bytes b;
    b.put(format);
    b.put(host->width), b.put(host->height), b.put(host->ppi);
    b.putBytes(host->background, 4);
    b.put(host->layer_count);
    for (std::uint32_t i = 0; i < host->layer_count; ++i)
        pp::putLayer(b, host->layers[i]);
    if (!send(std::uint32_t(pp::Message::Write), bytesOf(b)))
        return stopped(host->context, host->set_error, tr("(the plugin %1 stopped: %2)").arg(m_label, whyItEnded()));
    return relayWrite(host);
}

int PluginHost::relayWrite(const doodlebold_write_host* host) {
    bool refused = false;  // a piece of the file this side couldn't write: the save fails, whatever the helper says
    for (;;) {
        std::uint32_t type = 0;
        QByteArray body;
        const Wait w = receive(type, body);
        if (w == Wait::Stopped)
            return stopped(host->context, host->set_error, tr("(you stopped the plugin %1)").arg(m_label));
        if (w == Wait::Ended)
            return stopped(host->context, host->set_error,
                           tr("(the plugin %1 stopped while writing the file: %2)").arg(m_label, m_process->endReason()));
        pp::Bytes b = messageOf(body);
        switch (static_cast<pp::Message>(type)) {
        case pp::Message::GetPlane: {
            const auto plane = b.get<std::uint8_t>();
            const auto layer = b.get<std::uint32_t>();
            if (!plane || !layer || (*plane != std::uint8_t(pp::Plane::Composite) && *layer >= host->layer_count))
                return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
            const bool composite = *plane == std::uint8_t(pp::Plane::Composite), isMask = *plane == std::uint8_t(pp::Plane::Mask);
            const std::int32_t width = composite ? host->width : isMask ? host->layers[*layer].mask_width : host->layers[*layer].width;
            const std::int32_t height = composite ? host->height : isMask ? host->layers[*layer].mask_height : host->layers[*layer].height;
            const std::size_t channels = isMask ? 1 : 4;
            const std::size_t row = std::size_t(std::max(width, 0)) * channels;
            std::vector<std::uint16_t> values(row * std::size_t(std::max(height, 0)));
            const std::size_t stride = row * sizeof(std::uint16_t);
            const int ok = values.empty()                                                       ? 1
                           : composite                                                          ? host->get_composite(host->context, values.data(), stride)
                           : isMask ? host->get_mask(host->context, *layer, values.data(), stride)
                                    : host->get_pixels(host->context, *layer, values.data(), stride);
            for (std::int32_t first = 0; ok && first < height; first += std::int32_t(pp::kBandRows)) {
                const auto rows = std::uint32_t(std::min<std::int32_t>(std::int32_t(pp::kBandRows), height - first));
                pp::Bytes band;
                band.put(std::uint32_t(first));
                band.put(rows);
                band.putBytes(values.data() + std::size_t(first) * row, rows * stride);
                if (!send(std::uint32_t(pp::Message::Band), bytesOf(band)))
                    break;
            }
            pp::Bytes reply;
            reply.put(static_cast<std::int32_t>(ok));
            send(std::uint32_t(pp::Message::Reply), bytesOf(reply));
            break;
        }
        case pp::Message::WriteBytes: {
            pp::Bytes reply;
            const int written = host->write(host->context, body.constData(), std::size_t(body.size()));
            refused = refused || !written;
            reply.put(static_cast<std::int32_t>(written));
            send(std::uint32_t(pp::Message::Reply), bytesOf(reply));
            break;
        }
        case pp::Message::SetError:
            host->set_error(host->context, b.getText().value_or(std::string()).c_str());
            break;
        case pp::Message::WriteDone: {
            const std::int32_t result = b.get<std::int32_t>().value_or(DOODLEBOLD_ERROR_WRITE_FAILED);
            return result == DOODLEBOLD_OK && refused ? DOODLEBOLD_ERROR_WRITE_FAILED : result;
        }
        case pp::Message::Failed:
            return stopped(host->context, host->set_error,
                           tr("(the plugin %1 can't run: %2)").arg(m_label, QString::fromStdString(b.getText().value_or(std::string()))));
        default: return stopped(host->context, host->set_error, tr("(the plugin %1's helper broke its protocol)").arg(m_label));
        }
    }
}

// set_error for a filter call: the text into the call's `why`.
static void setWhy(void* why, const char* text) {
    *static_cast<QString*>(why) = QString::fromUtf8(text);
}

int PluginHost::filter(std::uint32_t filter, const FilterCall& call, std::vector<std::uint16_t>& out, QString& why) {
    const std::scoped_lock lock(m_mutex);
    m_cancelled = call.cancelled;
    const auto callMade = qScopeGuard([this] { m_cancelled = nullptr; });
    QString cantRun;
    if (!ensureRunning(&cantRun))
        return stopped(&why, setWhy, tr("the plugin %1 can't run: %2").arg(m_label, cantRun));
    pp::Bytes b;
    b.put(filter);
    for (const std::int32_t v : {call.canvasWidth, call.canvasHeight, call.x, call.y, call.width, call.height})
        b.put(v);
    b.put(call.seed);
    b.put(std::uint32_t(call.settings.size()));
    for (const double v : call.settings)
        b.put(v);
    const std::size_t inValues = std::size_t(call.width + 2 * call.reach) * std::size_t(call.height + 2 * call.reach) * 4;
    b.putBytes(call.pixels, inValues * sizeof(std::uint16_t));
    if (!send(std::uint32_t(pp::Message::Filter), bytesOf(b)))
        return stopped(&why, setWhy, tr("the plugin %1 stopped: %2").arg(m_label, whyItEnded()));
    return relayFilter(call, out, why);
}

int PluginHost::relayFilter(const FilterCall& call, std::vector<std::uint16_t>& out, QString& why) {
    for (;;) {
        std::uint32_t type = 0;
        QByteArray body;
        const Wait w = receive(type, body);
        if (w == Wait::Stopped)
            return stopped(&why, setWhy, tr("you stopped the plugin %1").arg(m_label));
        if (w == Wait::Ended)
            return stopped(&why, setWhy, tr("the plugin %1 stopped: %2").arg(m_label, m_process->endReason()));
        pp::Bytes b = messageOf(body);
        switch (static_cast<pp::Message>(type)) {
        case pp::Message::SetError: why = QString::fromStdString(b.getText().value_or(std::string())); break;
        case pp::Message::FilterDone: {
            const auto result = b.get<std::int32_t>();
            if (!result)
                return stopped(&why, setWhy, tr("the plugin %1's helper broke its protocol").arg(m_label));
            if (*result != DOODLEBOLD_OK)
                return *result;
            const std::size_t values = std::size_t(call.width) * std::size_t(call.height) * 4;
            if (b.left() != values * sizeof(std::uint16_t))
                return stopped(&why, setWhy, tr("the plugin %1's helper broke its protocol").arg(m_label));
            out.resize(values);
            std::memcpy(out.data(), b.getBytes(values * sizeof(std::uint16_t)), values * sizeof(std::uint16_t));
            return DOODLEBOLD_OK;
        }
        case pp::Message::Failed:
            return stopped(&why, setWhy,
                           tr("the plugin %1 can't run: %2").arg(m_label, QString::fromStdString(b.getText().value_or(std::string()))));
        default: return stopped(&why, setWhy, tr("the plugin %1's helper broke its protocol").arg(m_label));
        }
    }
}
}
