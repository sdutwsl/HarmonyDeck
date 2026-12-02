#include "glibc_broker.h"
#include "hd_exec_broker.h"

#include <IPCKit/ipc_kit.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits.h>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <thread>
#include <unordered_map>
#include <vector>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_BROKER"

namespace {
struct PendingExit {
    std::atomic<int> status{-1};
};

std::mutex startLock;
bool stopping = false;
std::mutex exitLock;
std::condition_variable guestExited;
std::unordered_map<int32_t, PendingExit *> pendingExits;
// The key is the NCP PID. The value is the PID observable by the guest
// caller, which owns the original fork for relayed starts.
std::unordered_map<int32_t, int32_t> liveGuests;
std::atomic<unsigned> activeRequests{0};
std::atomic<uint64_t> nextSessionId{1};
std::unordered_map<uint64_t, std::vector<int32_t>> sessionGuests;
std::mutex fexServerLock;
int32_t fexServerPid = -1;
std::mutex brokerLock;
pthread_t brokerThread;
int brokerListener = -1;
std::string brokerPath;
std::string brokerRoot;

std::mutex virglLock;
std::condition_variable virglCond;
bool virglCallbackDone = false;
int virglCallbackErr = NCP_ERR_INTERNAL;
OHIPCRemoteProxy *virglProxy = nullptr;
int32_t virglChildPid = -1;

void OnVirglCreated(int errCode, OHIPCRemoteProxy *remoteProxy)
{
    std::lock_guard<std::mutex> lock(virglLock);
    virglCallbackErr = errCode;
    if (virglProxy) {
        OH_IPCRemoteProxy_Destroy(virglProxy);
        virglProxy = nullptr;
    }
    if (errCode == NCP_NO_ERROR && remoteProxy) {
        virglProxy = remoteProxy;
    } else if (remoteProxy) {
        OH_IPCRemoteProxy_Destroy(remoteProxy);
    }
    virglCallbackDone = true;
    OH_LOG_INFO(LOG_APP, "virgl CreateNativeChildProcess callback err=%{public}d proxy=%{public}p",
                errCode, virglProxy);
    virglCond.notify_all();
}

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) close(fd_); }
    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;
    int get() const { return fd_; }
    int release() { int fd = fd_; fd_ = -1; return fd; }
private:
    int fd_;
};

void PruneGuestLogs(const std::string &path)
{
    constexpr size_t keep = 12;
    DIR *dir = opendir(path.c_str());
    if (!dir) {
        if (errno != ENOENT)
            OH_LOG_WARN(LOG_APP, "Cannot open NCP log directory errno=%{public}d", errno);
        return;
    }

    struct GuestLog {
        std::string name;
        timespec modified;
        off_t size;
    };
    std::vector<GuestLog> logs;
    size_t removed = 0, truncated = 0;
    const int directory = dirfd(dir);
    {
        std::lock_guard<std::mutex> lock(exitLock);
        while (auto *entry = readdir(dir)) {
            const char *name = entry->d_name;
            if (strncmp(name, "ncp-", 4) != 0 || name[4] < '0' || name[4] > '9') continue;
            char *end;
            const long pid = strtol(name + 4, &end, 10);
            if (pid <= 0 || pid > INT_MAX || strcmp(end, ".log") != 0 || liveGuests.count(pid)) continue;
            struct stat st{};
            if (fstatat(directory, name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode))
                logs.push_back({name, st.st_mtim, st.st_size});
        }
        std::sort(logs.begin(), logs.end(), [](const GuestLog &a, const GuestLog &b) {
            if (a.modified.tv_sec != b.modified.tv_sec) return a.modified.tv_sec > b.modified.tv_sec;
            if (a.modified.tv_nsec != b.modified.tv_nsec) return a.modified.tv_nsec > b.modified.tv_nsec;
            return a.name < b.name;
        });
        for (size_t i = 0; i < logs.size(); ++i) {
            const auto &log = logs[i];
            if (i >= keep) {
                if (unlinkat(directory, log.name.c_str(), 0) == 0) ++removed;
                else OH_LOG_WARN(LOG_APP, "Cannot remove %{public}s errno=%{public}d", log.name.c_str(), errno);
            } else if (log.size > HD_NCP_LOG_LIMIT) {
                Fd file(openat(directory, log.name.c_str(), O_WRONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
                struct stat st{};
                if (file.get() >= 0 && fstat(file.get(), &st) == 0 && S_ISREG(st.st_mode) &&
                    ftruncate(file.get(), HD_NCP_LOG_LIMIT) == 0) ++truncated;
                else OH_LOG_WARN(LOG_APP, "Cannot truncate %{public}s", log.name.c_str());
            }
        }
    }
    closedir(dir);
    OH_LOG_INFO(LOG_APP, "NCP log cleanup removed=%{public}zu truncated=%{public}zu keep=%{public}zu",
                removed, truncated, keep);
}

void *CaptureGuestLog(void *arg)
{
    Fd source(static_cast<int>(reinterpret_cast<intptr_t>(arg)));
    char marker;
    int received[HD_EXEC_FD_LIMIT];
    size_t count;
    if (hd_exec_recv(source.get(), &marker, sizeof(marker), received, &count) != sizeof(marker)) return nullptr;
    if (count != 1) {
        for (size_t i = 0; i < count; ++i) close(received[i]);
        return nullptr;
    }
    Fd file(received[0]);
    size_t remaining = HD_NCP_LOG_LIMIT;
    bool reported = false;
    char buffer[32 * 1024];
    // Relayed guests keep their original stdio mappings, including any copy
    // of this stream. Keep draining it even if the file stops accepting data.
    for (;;) {
        const ssize_t n = read(source.get(), buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (static_cast<size_t>(n) > remaining && !reported) {
            OH_LOG_INFO(LOG_APP, "NCP log reached %{public}d bytes. Discarding further output", HD_NCP_LOG_LIMIT);
            reported = true;
        }
        const size_t limit = std::min(remaining, static_cast<size_t>(n));
        remaining -= limit;
        for (size_t saved = 0; saved < limit;) {
            const ssize_t written = write(file.get(), buffer + saved, limit - saved);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) {
                OH_LOG_WARN(LOG_APP, "Cannot write NCP log errno=%{public}d. Discarding further output", errno);
                remaining = 0;
                reported = true;
                break;
            }
            saved += written;
        }
    }
    return nullptr;
}

void OnGlibcChildExit(int32_t pid, int32_t status)
{
    OH_LOG_INFO(LOG_APP, "NCP exit callback pid=%{public}d status=%{public}d", pid, status);
    std::lock_guard<std::mutex> lock(exitLock);
    liveGuests.erase(pid);
    auto it = pendingExits.find(pid);
    if (it != pendingExits.end()) it->second->status = status;
    guestExited.notify_all();
}

Ability_NativeChildProcess_ErrCode StartEntry(const char *libEntry, std::string &entryParam, int32_t &pid,
                                              NativeChildProcess_Fd *fd, PendingExit *pending, int32_t proxy = 0)
{
    std::lock_guard<std::mutex> starting(startLock);
    if (stopping && proxy > 0) return NCP_ERR_BUSY;
    static bool registered = false;
    if (!registered) {
        auto rc = OH_Ability_RegisterNativeChildProcessExitCallback(OnGlibcChildExit);
        if (rc != NCP_NO_ERROR) return rc;
        registered = true;
    }
    NativeChildProcess_Args args = {};
    args.entryParams = entryParam.data();
    args.fdList.head = fd;
    NativeChildProcess_Options options = {};
    options.isolationMode = NCP_ISOLATION_MODE_NORMAL;
    // An NCP can exit before Start returns. The callback waits until the
    // new pid has been inserted, including processes that fail at startup.
    std::lock_guard<std::mutex> lock(exitLock);
    auto rc = OH_Ability_StartNativeChildProcess(libEntry, args, options, &pid);
    if (rc == NCP_NO_ERROR) {
        liveGuests.emplace(pid, proxy > 0 ? proxy : pid);
        if (pending) pendingExits.emplace(pid, pending);
    }
    OH_LOG_INFO(LOG_APP, "NCP start entry=%{public}s rc=%{public}d pid=%{public}d param=%{public}s",
                libEntry, rc, pid, entryParam.c_str());
    return rc;
}

Ability_NativeChildProcess_ErrCode Start(std::string &specPath, int32_t &pid,
                                        NativeChildProcess_Fd *fd, PendingExit *pending, int32_t proxy = 0)
{
    return StartEntry("libhd_glibc_child.so:Main", specPath, pid, fd, pending, proxy);
}

bool InSandbox(const char *path, const std::string &root)
{
    char resolved[PATH_MAX];
    if (!realpath(path, resolved)) return false;
    return strncmp(resolved, root.c_str(), root.size()) == 0 &&
           (resolved[root.size()] == '/' || resolved[root.size()] == '\0');
}

enum class SpecKind { Invalid, Glibc, Fex, FexServer, Proton };

SpecKind ClassifySpec(const char *spec, size_t size, const std::string &root)
{
    const char *end = spec + size;
    const char *magic = spec;
    const char *nul = static_cast<const char *>(memchr(spec, '\0', static_cast<size_t>(end - spec)));
    if (!nul) return SpecKind::Invalid;
    spec = nul + 1;

    if (strcmp(magic, HD_EXEC_SPEC_MAGIC) == 0) {
        std::array<const char *, 6> fields{};
        for (auto &field : fields) {
            field = spec;
            auto *n = static_cast<const char *>(memchr(spec, '\0', static_cast<size_t>(end - spec)));
            if (!n) return SpecKind::Invalid;
            spec = n + 1;
        }
        // fields[0]=loader, [1]=libpath, [2]=preload, [3]=cwd, [4]=log_dir, [5]=program
        if (InSandbox(fields[0], root) && InSandbox(fields[2], root) &&
            InSandbox(fields[3], root) && InSandbox(fields[4], root) && InSandbox(fields[5], root)) {
            return SpecKind::Glibc;
        }
        return SpecKind::Invalid;
    }

    SpecKind kind = SpecKind::Invalid;
    if (strcmp(magic, HD_FEX_EXEC_MAGIC) == 0) kind = SpecKind::Fex;
    else if (strcmp(magic, HD_FEX_SERVER_MAGIC) == 0) kind = SpecKind::FexServer;
    else if (strcmp(magic, HD_PROTON_EXEC_MAGIC) == 0) kind = SpecKind::Proton;
    else return SpecKind::Invalid;

    // fields[0]=cwd, [1]=log_dir, [2]=argc
    std::array<const char *, 3> fields{};
    for (auto &field : fields) {
        field = spec;
        auto *n = static_cast<const char *>(memchr(spec, '\0', static_cast<size_t>(end - spec)));
        if (!n) return SpecKind::Invalid;
        spec = n + 1;
    }
    if (!InSandbox(fields[0], root) || !InSandbox(fields[1], root)) {
        return SpecKind::Invalid;
    }
    return kind;
}

uint64_t ExtractGameSession(const char *spec, size_t size)
{
    const char *p = spec;
    const char *end = spec + size;
    constexpr const char prefix[] = "HD_GAME_SESSION=";
    constexpr size_t plen = sizeof(prefix) - 1;
    while (p < end) {
        const char *nul = static_cast<const char *>(memchr(p, '\0', static_cast<size_t>(end - p)));
        if (!nul) break;
        if (static_cast<size_t>(nul - p) > plen && memcmp(p, prefix, plen) == 0) {
            return strtoull(p + plen, nullptr, 10);
        }
        p = nul + 1;
    }
    return 0;
}

void RegisterSessionGuest(uint64_t sid, int32_t pid)
{
    if (!sid || pid <= 0) return;
    std::lock_guard<std::mutex> lock(exitLock);
    sessionGuests[sid].push_back(pid);
}

void ReapGameSession(uint64_t sid)
{
    if (!sid) return;
    std::vector<int32_t> targets;
    {
        std::lock_guard<std::mutex> lock(exitLock);
        auto it = sessionGuests.find(sid);
        if (it == sessionGuests.end()) return;
        for (int32_t p : it->second) {
            if (liveGuests.count(p)) targets.push_back(p);
        }
        sessionGuests.erase(it);
    }
    if (targets.empty()) return;
    OH_LOG_INFO(LOG_APP, "reaping game session %{public}llu count=%{public}zu",
                static_cast<unsigned long long>(sid), targets.size());
    for (int32_t p : targets) kill(p, SIGTERM);
    std::unique_lock<std::mutex> lock(exitLock);
    auto allGone = [&] {
        for (int32_t p : targets) {
            if (liveGuests.count(p)) return false;
        }
        return true;
    };
    if (!guestExited.wait_for(lock, std::chrono::milliseconds(300), allGone)) {
        for (int32_t p : targets) {
            if (liveGuests.count(p)) kill(p, SIGKILL);
        }
        guestExited.wait_for(lock, std::chrono::milliseconds(300), allGone);
    }
}

bool MkdirP(const std::string &path)
{
    if (path.empty()) return false;
    std::string cur = path[0] == '/' ? "/" : "";
    size_t pos = path[0] == '/' ? 1 : 0;
    while (pos <= path.size()) {
        size_t next = path.find('/', pos);
        std::string part = (next == std::string::npos) ? path.substr(pos) : path.substr(pos, next - pos);
        if (!part.empty()) {
            if (cur.size() > 1 && cur.back() != '/') cur.push_back('/');
            cur += part;
            if (mkdir(cur.c_str(), 0755) < 0 && errno != EEXIST) return false;
        }
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return true;
}

bool WriteSpecFileAtomic(const std::string &path, const std::string &data)
{
    std::string tmp = path + ".XXXXXX";
    Fd file(mkstemp(tmp.data()));
    if (file.get() < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = write(file.get(), data.data() + off, data.size() - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            unlink(tmp.c_str());
            return false;
        }
        off += static_cast<size_t>(n);
    }
    if (rename(tmp.c_str(), path.c_str()) < 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

Ability_NativeChildProcess_ErrCode StartWithLog(const char *libEntry, std::string &specPath, int32_t &pid)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) < 0) return NCP_ERR_INTERNAL;
    Fd reader(sockets[0]), writer(sockets[1]);
    pthread_t capture;
    const int rc = pthread_create(&capture, nullptr, CaptureGuestLog,
                                  reinterpret_cast<void *>(static_cast<intptr_t>(reader.get())));
    if (rc != 0) {
        OH_LOG_ERROR(LOG_APP, "Cannot start NCP log capture errno=%{public}d", rc);
        return NCP_ERR_INTERNAL;
    }
    reader.release();
    pthread_detach(capture);

    char logName[] = HD_NCP_LOG_FD;
    NativeChildProcess_Fd log{logName, writer.get(), nullptr};
    return StartEntry(libEntry, specPath, pid, &log, nullptr);
}

bool EnsureFexServer(const std::string &root)
{
    std::lock_guard<std::mutex> lock(fexServerLock);
    const std::string steamBase = root + "/hd-steam";
    const std::string sockPath = steamBase + "/tmp/fex-server.sock";
    {
        std::lock_guard<std::mutex> el(exitLock);
        struct stat st{};
        if (fexServerPid > 0 && liveGuests.count(fexServerPid) &&
            lstat(sockPath.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
            return true;
        }
    }

    const std::string dataDir = steamBase + "/fex/server_data";
    const std::string cfgDir = steamBase + "/fex/server_config";
    const std::string logsDir = steamBase + "/logs";
    const std::string tmpDir = steamBase + "/tmp";
    MkdirP(dataDir + "/Server");
    MkdirP(cfgDir);
    MkdirP(logsDir);
    MkdirP(tmpDir);
    unlink(sockPath.c_str());

    const std::vector<std::string> fields = {
        HD_FEX_SERVER_MAGIC,
        steamBase,
        logsDir,
        "4",
        "FEXServer",
        "-f",
        "-p",
        "86400",
        "HOME=" + dataDir,
        "TMPDIR=" + tmpDir,
        "XDG_RUNTIME_DIR=" + tmpDir,
        "FEX_ROOTFS=" + steamBase + "/fex/rootfs",
        "FEX_APP_DATA_LOCATION=" + dataDir + "/",
        "FEX_APP_CONFIG_LOCATION=" + cfgDir + "/",
        "FEX_SERVERSOCKETPATH=" + sockPath,
    };
    std::string data;
    for (const auto &f : fields) {
        data += f;
        data.push_back('\0');
    }
    std::string specPath = logsDir + "/fexserver.spec";
    if (!WriteSpecFileAtomic(specPath, data)) {
        OH_LOG_ERROR(LOG_APP, "Cannot write FEXServer spec errno=%{public}d", errno);
        return false;
    }
    int32_t pid = -1;
    auto rc = StartWithLog("libhd_fex_child.so:Main", specPath, pid);
    if (rc != NCP_NO_ERROR || pid <= 0) {
        OH_LOG_ERROR(LOG_APP, "Start FEXServer NCP failed rc=%{public}d", rc);
        return false;
    }
    fexServerPid = pid;
    for (int i = 0; i < 60; ++i) {
        struct stat st{};
        if (lstat(sockPath.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
            OH_LOG_INFO(LOG_APP, "FEXServer ready pid=%{public}d after %{public}dms", pid, i * 50);
            return true;
        }
        {
            std::lock_guard<std::mutex> el(exitLock);
            if (!liveGuests.count(pid)) {
                OH_LOG_ERROR(LOG_APP, "FEXServer pid=%{public}d exited prematurely", pid);
                return false;
            }
        }
        usleep(50 * 1000);
    }
    OH_LOG_WARN(LOG_APP, "FEXServer pid=%{public}d socket wait timed out", pid);
    return false;
}

bool ValidFds(const hd_exec_fd_table &files, size_t count)
{
    if (files.count != count) return false;
    for (size_t i = 0; i < count; ++i) {
        if (files.target[i] < 0 || files.target[i] >= INT_MAX) return false;
        for (size_t j = 0; j < i; ++j) {
            if (files.target[j] == files.target[i]) return false;
        }
    }
    return true;
}

int SaveSpec(std::string &path, const char *data, size_t size)
{
    Fd file(mkstemp(path.data()));
    if (file.get() < 0) return errno;
    while (size) {
        ssize_t n = write(file.get(), data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? errno : EIO;
        data += n;
        size -= n;
    }
    return 0;
}

void Notify(int peer, int kind, int value)
{
    hd_exec_reply reply{kind, value};
    send(peer, &reply, sizeof(reply), MSG_NOSIGNAL);
}

void Watch(int peer, int32_t pid, PendingExit &pending)
{
    Notify(peer, HD_EXEC_STARTED, pid);
    int probe = kill(pid, 0);
    OH_LOG_INFO(LOG_APP, "relay pid=%{public}d kill(0)=%{public}d errno=%{public}d", pid, probe, probe < 0 ? errno : 0);
    for (;;) {
        int status = pending.status.load();
        if (status >= 0) {
            Notify(peer, HD_EXEC_EXITED, status);
            break;
        }
        pollfd item{peer, POLLIN, 0};
        int ready = poll(&item, 1, 50);
        if (ready < 0 && errno == EINTR) continue;
        if (ready == 0) continue;
        hd_exec_reply signal{};
        if (ready < 0 || recv(peer, &signal, sizeof(signal), MSG_TRUNC) != sizeof(signal)) {
            // The proxy was reaped or killed. The broker owns this NCP.
            if (pending.status.load() < 0) kill(pid, SIGTERM);
            break;
        }
        if (signal.kind == HD_EXEC_SIGNAL && hd_exec_forwardable(signal.value)) {
            int result = kill(pid, signal.value);
            OH_LOG_INFO(LOG_APP, "relay signal pid=%{public}d sig=%{public}d rc=%{public}d errno=%{public}d",
                        pid, signal.value, result, result < 0 ? errno : 0);
        }
    }
    std::lock_guard<std::mutex> lock(exitLock);
    pendingExits.erase(pid);
}

void Handle(int socket, const std::string &root)
{
    Fd peer(socket);
    ucred identity{};
    socklen_t length = sizeof(identity);
    if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &identity, &length) != 0 || identity.uid != getuid())
        return;
    timeval timeout{1, 0};
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    hd_exec_request request{};
    int received[HD_EXEC_FD_LIMIT];
    size_t count = 0;
    ssize_t len = hd_exec_recv(socket, &request, sizeof(request), received, &count);
    int error = 0;
    SpecKind kind = SpecKind::Invalid;
    if (len <= static_cast<ssize_t>(sizeof(request.files)) || !ValidFds(request.files, count)) {
        error = len < 0 ? errno : EINVAL;
    } else {
        kind = ClassifySpec(request.spec, len - sizeof(request.files), root);
        if (kind == SpecKind::Invalid) error = EINVAL;
    }
    const std::string logs = root + "/hd-steam/logs";
    std::string spec = logs + "/.exec-XXXXXX";
    bool created = false;
    uint64_t ownedSession = 0;
    uint64_t attachedSession = 0;
    if (!error) {
        if (kind == SpecKind::Proton || kind == SpecKind::Fex) {
            if (!EnsureFexServer(root)) {
                OH_LOG_WARN(LOG_APP, "EnsureFexServer returned false; proceeding anyway");
            }
        }
        const size_t size = len - sizeof(request.files);
        int parent = 0;
        {
            std::lock_guard<std::mutex> lock(exitLock);
            auto it = liveGuests.find(request.files.parent_pid);
            if (it != liveGuests.end()) parent = it->second;
        }
        char fields[512];
        size_t extension = 0;
        extension += snprintf(fields + extension, sizeof(fields) - extension,
                              "HD_EXEC_PROXY_PID=%d", identity.pid) + 1;
        if (parent) {
            extension += snprintf(fields + extension, sizeof(fields) - extension,
                                  "HD_EXEC_PARENT_PID=%d", parent) + 1;
        }
        if (kind == SpecKind::Proton) {
            ownedSession = nextSessionId.fetch_add(1);
            extension += snprintf(fields + extension, sizeof(fields) - extension,
                                  "HD_FILES_DIR=%s", root.c_str()) + 1;
            extension += snprintf(fields + extension, sizeof(fields) - extension,
                                  "HD_GAME_SESSION=%llu", static_cast<unsigned long long>(ownedSession)) + 1;
        } else if (kind == SpecKind::Fex) {
            attachedSession = ExtractGameSession(request.spec, size);
        }
        if (extension > sizeof(request.spec) - size) error = E2BIG;
        else {
            memcpy(request.spec + size, fields, extension);
            error = SaveSpec(spec, request.spec, size + extension);
        }
        created = error == 0 || spec.compare(spec.size() - 6, 6, "XXXXXX") != 0;
    }
    int sockets[2] = {-1, -1};
    if (!error && socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) < 0) error = errno;
    Fd source(sockets[0]), handoff(sockets[1]);
    if (!error && hd_exec_send(source.get(), &request.files, sizeof(request.files), received, count) < 0)
        error = errno;
    for (size_t i = 0; i < count; ++i) close(received[i]);
    PendingExit pending;
    int32_t pid = -1;
    if (!error) {
        char name[] = HD_EXEC_HANDOFF_FD;
        NativeChildProcess_Fd item{name, handoff.get(), nullptr};
        const char *entry = (kind == SpecKind::Glibc) ? "libhd_glibc_child.so:Main" : "libhd_fex_child.so:Main";
        auto rc = StartEntry(entry, spec, pid, &item, &pending, identity.pid);
        if (rc != NCP_NO_ERROR) error = rc == NCP_ERR_BUSY ? EAGAIN : EIO;
        else {
            if (ownedSession) RegisterSessionGuest(ownedSession, pid);
            else if (attachedSession) RegisterSessionGuest(attachedSession, pid);
        }
    }
    if (error) {
        OH_LOG_WARN(LOG_APP, "relay request failed peer=%{public}d kind=%{public}d errno=%{public}d",
                    identity.pid, static_cast<int>(kind), error);
        Notify(socket, HD_EXEC_STARTED, -error);
    } else {
        OH_LOG_INFO(LOG_APP, "relay peer=%{public}d guest=%{public}d kind=%{public}d fds=%{public}zu",
                    identity.pid, pid, static_cast<int>(kind), count);
        Watch(socket, pid, pending);
        if (ownedSession) ReapGameSession(ownedSession);
    }
    if (created) unlink(spec.c_str());
}

void *Listen(void *)
{
    for (;;) {
        int socket = accept4(brokerListener, nullptr, nullptr, SOCK_CLOEXEC);
        if (socket < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (activeRequests.fetch_add(1) >= 64) {
            Notify(socket, HD_EXEC_STARTED, -EAGAIN);
            close(socket);
            --activeRequests;
            continue;
        }
        std::thread([socket, root = brokerRoot] {
            Handle(socket, root);
            --activeRequests;
        }).detach();
    }
    return nullptr;
}
} // namespace

Ability_NativeChildProcess_ErrCode hd_start_glibc(std::string &specPath, int32_t &pid)
{
    return StartWithLog("libhd_glibc_child.so:Main", specPath, pid);
}

Ability_NativeChildProcess_ErrCode hd_start_proton_probe(const std::string &filesDir, const std::string &exePath,
                                                         int32_t &pid)
{
    char root[PATH_MAX];
    if (!realpath(filesDir.c_str(), root)) return NCP_ERR_INTERNAL;
    const std::string rootStr(root);
    if (!EnsureFexServer(rootStr)) {
        OH_LOG_WARN(LOG_APP, "hd_start_proton_probe: EnsureFexServer failed");
    }
    const std::string steamBase = rootStr + "/hd-steam";
    const std::string logsDir = steamBase + "/logs";
    MkdirP(logsDir);
    std::string cwd = steamBase + "/fex";
    auto slash = exePath.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        std::string dir = exePath.substr(0, slash);
        struct stat st{};
        if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) cwd = dir;
    }
    const uint64_t sid = nextSessionId.fetch_add(1);
    const std::vector<std::string> fields = {
        HD_PROTON_EXEC_MAGIC,
        cwd,
        logsDir,
        "3",
        "proton",
        "waitforexitandrun",
        exePath,
        "HD_FILES_DIR=" + rootStr,
        "HD_GAME_SESSION=" + std::to_string(sid),
        "SteamAppId=999999",
        "STEAM_COMPAT_APP_ID=999999",
        "STEAM_COMPAT_DATA_PATH=" + steamBase + "/compatdata/999999",
    };
    std::string data;
    for (const auto &f : fields) {
        data += f;
        data.push_back('\0');
    }
    std::string specPath = logsDir + "/fex-probe.spec";
    if (!WriteSpecFileAtomic(specPath, data)) return NCP_ERR_INTERNAL;
    auto rc = StartWithLog("libhd_fex_child.so:Main", specPath, pid);
    if (rc == NCP_NO_ERROR && pid > 0) {
        RegisterSessionGuest(sid, pid);
    }
    return rc;
}

Ability_NativeChildProcess_ErrCode hd_start_virgl(const std::string &filesDir, int32_t &pid)
{
    std::unique_lock<std::mutex> vlock(virglLock);
    virglCallbackDone = false;
    virglCallbackErr = NCP_ERR_INTERNAL;
    if (virglProxy) {
        OH_IPCRemoteProxy_Destroy(virglProxy);
        virglProxy = nullptr;
    }
    virglChildPid = -1;
    vlock.unlock();

    int rc = OH_Ability_CreateNativeChildProcess("libhd_virgl_child.so", OnVirglCreated);
    OH_LOG_INFO(LOG_APP, "virgl CreateNativeChildProcess rc=%{public}d", rc);
    if (rc != NCP_NO_ERROR) return static_cast<Ability_NativeChildProcess_ErrCode>(rc);

    vlock.lock();
    bool done = virglCond.wait_for(vlock, std::chrono::seconds(5), [] { return virglCallbackDone; });
    if (!done || virglCallbackErr != NCP_NO_ERROR || !virglProxy) {
        int err = done ? virglCallbackErr : static_cast<int>(NCP_ERR_CONNECTION_FAILED);
        OH_LOG_ERROR(LOG_APP, "virgl child connect failed done=%{public}d err=%{public}d", done, err);
        return static_cast<Ability_NativeChildProcess_ErrCode>(err ? err : NCP_ERR_INTERNAL);
    }

    OHIPCParcel *req = OH_IPCParcel_Create();
    OHIPCParcel *reply = OH_IPCParcel_Create();
    OH_IPC_MessageOption opt = {OH_IPC_REQUEST_MODE_SYNC, 0, nullptr};
    int32_t status = -1;
    int32_t childPid = -1;
    int sendRc = OH_IPC_MEM_ALLOCATOR_ERROR;
    if (req && reply && OH_IPCParcel_WriteString(req, filesDir.c_str()) == OH_IPC_SUCCESS) {
        sendRc = OH_IPCRemoteProxy_SendRequest(virglProxy, 1, req, reply, &opt);
        if (sendRc == OH_IPC_SUCCESS) {
            OH_IPCParcel_ReadInt32(reply, &status);
            OH_IPCParcel_ReadInt32(reply, &childPid);
        }
    }
    if (req) OH_IPCParcel_Destroy(req);
    if (reply) OH_IPCParcel_Destroy(reply);
    OH_LOG_INFO(LOG_APP, "virgl configure sendRc=%{public}d status=%{public}d pid=%{public}d",
                sendRc, status, childPid);
    if (sendRc != OH_IPC_SUCCESS || status != 0 || childPid <= 0) {
        OH_IPCRemoteProxy_Destroy(virglProxy);
        virglProxy = nullptr;
        return NCP_ERR_INTERNAL;
    }
    virglChildPid = childPid;
    pid = childPid;
    {
        std::lock_guard<std::mutex> lock(exitLock);
        liveGuests.emplace(pid, pid);
    }
    return NCP_NO_ERROR;
}

int hd_start_exec_broker(const std::string &filesDir)
{
    std::lock_guard<std::mutex> guard(brokerLock);
    if (brokerListener >= 0) return 0;
    char root[PATH_MAX];
    if (!realpath(filesDir.c_str(), root)) return -errno;
    const auto path = filesDir + "/" + HD_EXEC_SOCKET;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) return -ENAMETOOLONG;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    Fd fd(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
    if (fd.get() < 0) return -errno;
    // A previous instance may have left its socket node after exiting.
    struct stat st{};
    if (lstat(path.c_str(), &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) return -EEXIST;
        if (connect(fd.get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) return -EADDRINUSE;
        if (errno != ECONNREFUSED || unlink(path.c_str()) < 0) return -errno;
    }
    if (bind(fd.get(), reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) return -errno;
    if (listen(fd.get(), 32) < 0) {
        const int error = errno;
        unlink(path.c_str());
        return -error;
    }
    PruneGuestLogs(std::string(root) + "/hd-steam/logs");
    brokerPath = path;
    brokerRoot = root;
    brokerListener = fd.get();
    int rc = pthread_create(&brokerThread, nullptr, Listen, nullptr);
    if (rc != 0) {
        brokerListener = -1;
        unlink(path.c_str());
        return -rc;
    }
    fd.release();
    {
        std::lock_guard<std::mutex> starting(startLock);
        stopping = false;
    }
    OH_LOG_INFO(LOG_APP, "broker listening at %{public}s", path.c_str());
    return 0;
}

bool hd_glibc_running(int32_t pid)
{
    if (pid <= 0) return false;
    {
        std::lock_guard<std::mutex> vlock(virglLock);
        if (pid == virglChildPid) {
            if (kill(pid, 0) == 0 || errno == EPERM) return true;
            virglChildPid = -1;
            std::lock_guard<std::mutex> lock(exitLock);
            liveGuests.erase(pid);
            return false;
        }
    }
    std::lock_guard<std::mutex> lock(exitLock);
    return liveGuests.find(pid) != liveGuests.end();
}

void hd_stop_exec_broker()
{
    {
        std::lock_guard<std::mutex> vlock(virglLock);
        if (virglProxy) {
            OHIPCParcel *req = OH_IPCParcel_Create();
            OHIPCParcel *reply = OH_IPCParcel_Create();
            OH_IPC_MessageOption opt = {OH_IPC_REQUEST_MODE_SYNC, 0, nullptr};
            if (req && reply) {
                OH_IPCRemoteProxy_SendRequest(virglProxy, 2, req, reply, &opt);
            }
            if (req) OH_IPCParcel_Destroy(req);
            if (reply) OH_IPCParcel_Destroy(reply);
            OH_IPCRemoteProxy_Destroy(virglProxy);
            virglProxy = nullptr;
        }
        virglChildPid = -1;
    }
    std::lock_guard<std::mutex> guard(brokerLock);
    {
        std::lock_guard<std::mutex> starting(startLock);
        stopping = true;
    }
    if (brokerListener >= 0) {
        shutdown(brokerListener, SHUT_RDWR);
        pthread_join(brokerThread, nullptr);
        close(brokerListener);
        brokerListener = -1;
        unlink(brokerPath.c_str());
        brokerPath.clear();
    }
    {
        std::lock_guard<std::mutex> fl(fexServerLock);
        fexServerPid = -1;
    }
    std::unique_lock<std::mutex> lock(exitLock);
    OH_LOG_INFO(LOG_APP, "broker stopping with %{public}zu live guests", liveGuests.size());
    for (auto &guest : liveGuests) kill(guest.first, SIGTERM);
    auto empty = [] { return liveGuests.empty(); };
    if (!guestExited.wait_for(lock, std::chrono::milliseconds(250), empty)) {
        for (auto &guest : liveGuests) kill(guest.first, SIGKILL);
        guestExited.wait_for(lock, std::chrono::milliseconds(500), empty);
    }
}
