#define _GNU_SOURCE
#include <AbilityKit/native_child_process.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <hilog/log.h>
#include <limits.h>
#include <pthread.h>
#include <qos/qos.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

#include "hd_exec_broker.h"

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x0000
#define LOG_TAG "HD_FEX"

extern char **environ;

namespace {

typedef int (*hd_fex_main_fn)(int argc, char **argv, char **const envp);

struct FexSpec {
    std::string raw;
    std::string magic;
    std::string cwd;
    std::string log_dir;
    std::vector<std::string> argv;
    std::vector<std::string> env;
};

[[noreturn]] void fail(const char *stage)
{
    int error = errno;
    OH_LOG_ERROR(LOG_APP, "pid=%{public}d %{public}s errno=%{public}d (%{public}s)",
                 getpid(), stage, error, strerror(error));
    dprintf(STDERR_FILENO, "HD_FEX: %s errno=%d (%s)\n", stage, error, strerror(error));
    _exit(125);
}

const char *next_field(const char **cursor, const char *end)
{
    const char *value = *cursor;
    const char *nul = static_cast<const char *>(memchr(value, '\0', static_cast<size_t>(end - value)));
    if (!nul) {
        errno = EINVAL;
        fail("unterminated fex spec field");
    }
    *cursor = nul + 1;
    return value;
}

FexSpec load_spec(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) fail("open fex spec");
    struct stat st{};
    if (fstat(fd, &st) < 0) fail("stat fex spec");
    if (!S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > HD_EXEC_SPEC_LIMIT) {
        errno = EINVAL;
        fail("fex spec size");
    }
    FexSpec spec;
    spec.raw.resize(static_cast<size_t>(st.st_size));
    size_t got = 0;
    while (got < spec.raw.size()) {
        ssize_t n = read(fd, spec.raw.data() + got, spec.raw.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (n == 0) errno = EIO;
            fail("read fex spec");
        }
        got += static_cast<size_t>(n);
    }
    close(fd);

    const char *cursor = spec.raw.data();
    const char *end = cursor + spec.raw.size();
    spec.magic = next_field(&cursor, end);
    if (spec.magic != HD_FEX_EXEC_MAGIC &&
        spec.magic != HD_FEX_SERVER_MAGIC &&
        spec.magic != HD_PROTON_EXEC_MAGIC) {
        errno = EINVAL;
        fail("unexpected fex spec magic");
    }
    spec.cwd = next_field(&cursor, end);
    spec.log_dir = next_field(&cursor, end);
    const char *count_str = next_field(&cursor, end);
    char *after = nullptr;
    unsigned long argc = strtoul(count_str, &after, 10);
    if (count_str[0] < '1' || count_str[0] > '9' || *after || argc > static_cast<size_t>(end - cursor)) {
        errno = EINVAL;
        fail("fex spec argc");
    }
    spec.argv.reserve(argc);
    for (size_t i = 0; i < argc; ++i) {
        spec.argv.emplace_back(next_field(&cursor, end));
    }
    while (cursor != end) {
        const char *kv = next_field(&cursor, end);
        const char *eq = strchr(kv, '=');
        if (!eq || eq == kv) {
            errno = EINVAL;
            fail("fex spec env field");
        }
        spec.env.emplace_back(kv);
    }
    return spec;
}

void mark_bootstrap_fds()
{
    DIR *open_fds = opendir("/proc/self/fd");
    if (!open_fds) fail("list NCP bootstrap descriptors");
    const int dir_fd = dirfd(open_fds);
    struct dirent *entry;
    while ((entry = readdir(open_fds)) != nullptr) {
        char *end = nullptr;
        long fd = strtol(entry->d_name, &end, 10);
        if (!*end && fd > STDERR_FILENO && fd != dir_fd) {
            fcntl(static_cast<int>(fd), F_SETFD, FD_CLOEXEC);
        }
    }
    closedir(open_fds);
}

void restore_guest_fds(int handoff)
{
    struct hd_exec_fd_table table{};
    int received[HD_EXEC_FD_LIMIT];
    int copies[HD_EXEC_FD_LIMIT];
    size_t count = 0;
    if (hd_exec_recv(handoff, &table, sizeof(table), received, &count) != sizeof(table) ||
        count != table.count) {
        errno = EINVAL;
        fail("receive FEX descriptor handoff");
    }
    close(handoff);
    int next = STDERR_FILENO + 1;
    unsigned int stdio_mask = 0;
    for (size_t i = 0; i < count; ++i) {
        const int fd = table.target[i];
        if (fd < 0 || fd == INT_MAX) {
            errno = EINVAL;
            fail("validate FEX descriptor number");
        }
        if (fd >= next) next = fd + 1;
        if (fd <= STDERR_FILENO) stdio_mask |= 1u << fd;
    }
    for (size_t i = 0; i < count; ++i) {
        copies[i] = fcntl(received[i], F_DUPFD_CLOEXEC, next);
        if (copies[i] < 0) fail("duplicate FEX descriptor for remapping");
        close(received[i]);
    }
    for (size_t i = 0; i < count; ++i) {
        if (dup2(copies[i], table.target[i]) < 0) fail("restore FEX descriptor");
        close(copies[i]);
    }
    for (int fd = STDIN_FILENO; fd <= STDERR_FILENO; ++fd) {
        if (!(stdio_mask & (1u << fd))) close(fd);
    }
    OH_LOG_INFO(LOG_APP, "restored %{public}zu FEX descriptors in pid=%{public}d", count, getpid());
}

void redirect_guest_log(int stream, const std::string &dir, pid_t pid)
{
    if (stream < 0) {
        errno = EBADF;
        fail("missing NCP log stream");
    }
    std::string log_path = dir + "/ncp-" + std::to_string(pid) + ".log";
    int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) fail("open FEX NCP log");
    const char marker = 'L';
    if (hd_exec_send(stream, &marker, sizeof(marker), &fd, 1) != sizeof(marker)) {
        fail("send FEX NCP log descriptor");
    }
    close(fd);
    if (dup2(stream, STDERR_FILENO) < 0 || dup2(stream, STDOUT_FILENO) < 0) {
        fail("redirect FEX NCP output");
    }
    if (stream > STDERR_FILENO) close(stream);
}

void apply_environment(const std::vector<std::string> &env)
{
    clearenv();
    for (const auto &kv : env) {
        char *copy = strdup(kv.c_str());
        if (copy) putenv(copy);
    }
}

bool mkdir_p(const std::string &path)
{
    if (path.empty()) return false;
    std::string cur;
    size_t pos = 0;
    if (path[0] == '/') {
        cur = "/";
        pos = 1;
    }
    while (pos <= path.size()) {
        size_t next = path.find('/', pos);
        std::string part = (next == std::string::npos) ? path.substr(pos) : path.substr(pos, next - pos);
        if (!part.empty()) {
            if (cur.size() > 1 && cur.back() != '/') cur.push_back('/');
            cur += part;
            if (mkdir(cur.c_str(), 0755) < 0 && errno != EEXIST) {
                return false;
            }
        }
        if (next == std::string::npos) break;
        pos = next + 1;
    }
    return true;
}

bool file_exists(const std::string &path)
{
    struct stat st{};
    return lstat(path.c_str(), &st) == 0;
}

bool write_all_file(const std::string &path, const void *data, size_t size, bool append = false)
{
    int flags = O_WRONLY | O_CREAT | O_CLOEXEC | (append ? O_APPEND : O_TRUNC);
    int fd = open(path.c_str(), flags, 0644);
    if (fd < 0) return false;
    const char *p = static_cast<const char *>(data);
    size_t off = 0;
    while (off < size) {
        ssize_t n = write(fd, p + off, size - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            return false;
        }
        off += static_cast<size_t>(n);
    }
    return close(fd) == 0;
}

bool copy_file(const std::string &src, const std::string &dst)
{
    int in = open(src.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    struct stat st{};
    mode_t mode = 0644;
    if (fstat(in, &st) == 0) {
        mode = st.st_mode & 0777;
        if (!mode) mode = 0644;
    }
    int out = open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (out < 0) {
        close(in);
        return false;
    }
    char buf[65536];
    bool ok = true;
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;
        if (n < 0) { ok = false; break; }
        size_t off = 0;
        while (off < static_cast<size_t>(n)) {
            ssize_t w = write(out, buf + off, static_cast<size_t>(n) - off);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) { ok = false; break; }
            off += static_cast<size_t>(w);
        }
        if (!ok) break;
    }
    close(in);
    if (close(out) < 0) ok = false;
    return ok;
}

bool copy_tree(const std::string &src, const std::string &dst)
{
    if (!mkdir_p(dst)) return false;
    DIR *dir = opendir(src.c_str());
    if (!dir) return false;
    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        std::string s = src + "/" + ent->d_name;
        std::string d = dst + "/" + ent->d_name;
        struct stat st{};
        if (lstat(s.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (!copy_tree(s, d)) { ok = false; break; }
        } else if (S_ISREG(st.st_mode)) {
            if (!copy_file(s, d)) { ok = false; break; }
        } else if (S_ISLNK(st.st_mode)) {
            // Convert any source symlink into OHOS virtual symlink marker.
            char target[PATH_MAX];
            ssize_t len = readlink(s.c_str(), target, sizeof(target) - 1);
            if (len > 0) {
                std::string marker("HD_SLNK\0", 8);
                marker.append(target, static_cast<size_t>(len));
                if (!write_all_file(d, marker.data(), marker.size())) { ok = false; break; }
            }
        }
    }
    closedir(dir);
    return ok;
}

void remove_tree(const std::string &path)
{
    struct stat st{};
    if (lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(path.c_str());
        if (dir) {
            struct dirent *ent;
            while ((ent = readdir(dir)) != nullptr) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
                remove_tree(path + "/" + ent->d_name);
            }
            closedir(dir);
        }
        rmdir(path.c_str());
    } else {
        unlink(path.c_str());
    }
}

void write_virtual_symlink(const std::string &path, const std::string &target)
{
    std::string marker("HD_SLNK\0", 8);
    marker += target;
    write_all_file(path, marker.data(), marker.size());
}

void normalize_user_reg(const std::string &regPath)
{
    int fd = open(regPath.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024) {
        close(fd);
        return;
    }
    std::string data(static_cast<size_t>(st.st_size), '\0');
    size_t got = 0;
    while (got < data.size()) {
        ssize_t n = read(fd, data.data() + got, data.size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    close(fd);
    data.resize(got);

    bool changed = false;
    for (const char *oldPat : {"\\\\users\\\\wsl", "\\\\users\\\\wine"}) {
        const std::string from(oldPat);
        const std::string to("\\\\users\\\\steamuser");
        size_t pos = 0;
        while ((pos = data.find(from, pos)) != std::string::npos) {
            data.replace(pos, from.size(), to);
            pos += to.size();
            changed = true;
        }
    }
    if (changed) {
        write_all_file(regPath, data.data(), data.size());
    }
}

void seed_wine_prefix(const std::string &fexBase, const std::string &winePrefix)
{
    const std::string seeded = winePrefix + "/.hd_seeded";
    const std::string dos = winePrefix + "/dosdevices";
    if (!file_exists(seeded)) {
        OH_LOG_INFO(LOG_APP, "Seeding Wine prefix %{public}s from %{public}s", winePrefix.c_str(), fexBase.c_str());
        const std::string seedDir = fexBase + "/prefix-seed";
        if (file_exists(seedDir)) {
            copy_tree(seedDir, winePrefix);
        }
        const std::string sys32 = winePrefix + "/drive_c/windows/system32";
        mkdir_p(sys32);
        for (const char *dll : {"d3d11.dll", "dxgi.dll", "d3d10core.dll", "d3d9.dll"}) {
            std::string src = fexBase + "/" + dll;
            if (file_exists(src)) copy_file(src, sys32 + "/" + dll);
        }
        const std::string wineWin64 = fexBase + "/rootfs/usr/lib/x86_64-linux-gnu/wine/x86_64-windows";
        for (const char *dll : {"d3dcompiler_47.dll", "mmdevapi.dll"}) {
            std::string src = wineWin64 + "/" + dll;
            if (file_exists(src)) copy_file(src, sys32 + "/" + dll);
        }
        static const char kRegDrivers[] =
            "\n[Software\\\\Wine\\\\Drivers] 1700000000\n"
            "#time=1df000000000000\n"
            "\"Audio\"=\"alsa\"\n"
            "\"Graphics\"=\"wayland\"\n";
        write_all_file(winePrefix + "/user.reg", kRegDrivers, sizeof(kRegDrivers) - 1, true);
        write_all_file(seeded, "1\n", 2);
    }
    // Match Valve Proton's steamuser profile and ensure known folders exist so
    // Unity's Application.persistentDataPath (LocalLow) and Steam Cloud saves work.
    const std::string userDir = winePrefix + "/drive_c/users/steamuser";
    for (const char *sub : {
             "/AppData/Local", "/AppData/LocalLow", "/AppData/Roaming",
             "/Documents", "/Desktop", "/Temp",
         }) {
        mkdir_p(userDir + sub);
    }
    normalize_user_reg(winePrefix + "/user.reg");
    // Always guarantee virtual dosdevices symlinks exist in HAP sandbox.
    mkdir_p(dos);
    write_virtual_symlink(dos + "/c:", "../drive_c");
    write_virtual_symlink(dos + "/z:", "/");
}

bool wineserver_socket_in_dir(const std::string &baseDir)
{
    DIR *dir = opendir(baseDir.c_str());
    if (!dir) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strncmp(ent->d_name, "server-", 7) != 0) continue;
        std::string sock = baseDir + "/" + ent->d_name + "/socket";
        struct stat st{};
        if (lstat(sock.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
            found = true;
            break;
        }
    }
    closedir(dir);
    return found;
}

bool wineserver_socket_ready(const std::string &winePrefix, const std::string &tmpDir)
{
    // Ubuntu Wine stores its randomized tmpdir name (relative to TMPDIR, or absolute)
    // in <WINEPREFIX>/wineserver.
    int fd = open((winePrefix + "/wineserver").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char buf[PATH_MAX];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) --n;
            buf[n] = '\0';
            if (n > 0) {
                std::string wsDir = (buf[0] == '/') ? std::string(buf) : (tmpDir + "/" + buf);
                if (wineserver_socket_in_dir(wsDir)) return true;
            }
        }
    }
    return wineserver_socket_in_dir(tmpDir + "/.wine-" + std::to_string(getuid()));
}

// Launch persistent foreground wineserver64 via exec-broker.sock and hold the
// control socket open so broker cleanly terminates wineserver when we exit.
int start_foreground_wineserver(const std::string &brokerSock, const std::string &cwd,
                                const std::string &logDir, const std::string &wineserverPath)
{
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (brokerSock.size() >= sizeof(addr.sun_path)) return -1;
    memcpy(addr.sun_path, brokerSock.c_str(), brokerSock.size() + 1);

    auto req = std::make_unique<hd_exec_request>();
    memset(req.get(), 0, sizeof(hd_exec_request));
    req->files.parent_pid = getpid();

    char *out = req->spec;
    char *end = req->spec + HD_EXEC_SPEC_LIMIT;
    auto push = [&](const std::string &s) -> bool {
        size_t n = s.size() + 1;
        if (n > static_cast<size_t>(end - out)) return false;
        memcpy(out, s.c_str(), n);
        out += n;
        return true;
    };

    bool ok = push(HD_FEX_EXEC_MAGIC) && push(cwd) && push(logDir) && push("4") &&
              push("FEX") && push(wineserverPath) && push("-f") && push("-p");
    for (char **ep = environ; ok && ep && *ep; ++ep) {
        if (strncmp(*ep, "HD_EXEC_PARENT_PID=", 19) == 0 ||
            strncmp(*ep, "HD_EXEC_PROXY_PID=", 18) == 0) continue;
        ok = push(*ep);
    }
    if (!ok) return -1;

    int fds[3];
    size_t fd_count = 0;
    for (int fd = 0; fd <= 2; ++fd) {
        int fl = fcntl(fd, F_GETFD);
        if (fl >= 0 && !(fl & FD_CLOEXEC)) {
            req->files.target[fd_count] = fd;
            fds[fd_count++] = fd;
        }
    }
    req->files.count = static_cast<uint32_t>(fd_count);

    int sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    const size_t spec_size = static_cast<size_t>(out - req->spec);
    if (connect(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0 ||
        hd_exec_send(sock, req.get(), sizeof(req->files) + spec_size, fds, fd_count) < 0) {
        close(sock);
        return -1;
    }
    hd_exec_reply rep{};
    ssize_t n;
    do n = recv(sock, &rep, sizeof(rep), MSG_TRUNC); while (n < 0 && errno == EINTR);
    if (n != sizeof(rep) || rep.kind != HD_EXEC_STARTED || rep.value < 0) {
        OH_LOG_WARN(LOG_APP, "pre-start wineserver failed n=%{public}zd kind=%{public}d val=%{public}d",
                    n, rep.kind, rep.value);
        close(sock);
        return -1;
    }
    OH_LOG_INFO(LOG_APP, "pre-started foreground wineserver NCP pid=%{public}d", rep.value);
    return sock;
}

std::string get_env_str(const char *name, const std::string &fallback = "")
{
    const char *v = getenv(name);
    return (v && *v) ? std::string(v) : fallback;
}

int run_fex_entry(const std::vector<std::string> &args)
{
    void *handle = dlopen("libhd_fex.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        OH_LOG_ERROR(LOG_APP, "dlopen(libhd_fex.so) failed: %{public}s", dlerror());
        dprintf(STDERR_FILENO, "HD_FEX: dlopen(libhd_fex.so) failed: %s\n", dlerror());
        return 125;
    }
    auto fn = reinterpret_cast<hd_fex_main_fn>(dlsym(handle, "hd_fex_main"));
    if (!fn) {
        OH_LOG_ERROR(LOG_APP, "dlsym(hd_fex_main) failed: %{public}s", dlerror());
        return 125;
    }
    std::vector<char *> c_argv;
    c_argv.reserve(args.size() + 1);
    for (const auto &a : args) c_argv.push_back(const_cast<char *>(a.c_str()));
    c_argv.push_back(nullptr);
    return fn(static_cast<int>(args.size()), c_argv.data(), environ);
}

int run_fex_server_entry(const std::vector<std::string> &args)
{
    void *handle = dlopen("libhd_fex_server.so", RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        OH_LOG_ERROR(LOG_APP, "dlopen(libhd_fex_server.so) failed: %{public}s", dlerror());
        dprintf(STDERR_FILENO, "HD_FEX: dlopen(libhd_fex_server.so) failed: %s\n", dlerror());
        return 125;
    }
    auto fn = reinterpret_cast<hd_fex_main_fn>(dlsym(handle, "hd_fex_server_main"));
    if (!fn) {
        OH_LOG_ERROR(LOG_APP, "dlsym(hd_fex_server_main) failed: %{public}s", dlerror());
        return 125;
    }
    std::vector<char *> c_argv;
    c_argv.reserve(args.size() + 1);
    for (const auto &a : args) c_argv.push_back(const_cast<char *>(a.c_str()));
    c_argv.push_back(nullptr);
    return fn(static_cast<int>(args.size()), c_argv.data(), environ);
}

int run_proton(const FexSpec &spec)
{
    const std::string verb = spec.argv.size() >= 2 ? spec.argv[1] : "";
    if (verb == "getcompatpath") {
        std::string p = spec.argv.size() >= 3 ? spec.argv[2] : "";
        if (!p.empty() && p[0] == '/') {
            std::string out = "Z:";
            for (char c : p) out.push_back(c == '/' ? '\\' : c);
            out.push_back('\n');
            (void)write(STDOUT_FILENO, out.data(), out.size());
        } else {
            p.push_back('\n');
            (void)write(STDOUT_FILENO, p.data(), p.size());
        }
        return 0;
    }
    if (verb == "getnativepath") {
        std::string p = spec.argv.size() >= 3 ? spec.argv[2] : "";
        if (p.size() >= 2 && (p[0] == 'Z' || p[0] == 'z') && p[1] == ':') {
            std::string out;
            for (size_t i = 2; i < p.size(); ++i) out.push_back(p[i] == '\\' ? '/' : p[i]);
            out.push_back('\n');
            (void)write(STDOUT_FILENO, out.data(), out.size());
        } else {
            p.push_back('\n');
            (void)write(STDOUT_FILENO, p.data(), p.size());
        }
        return 0;
    }
    if (verb == "destroyprefix") {
        std::string compat = get_env_str("STEAM_COMPAT_DATA_PATH");
        std::string filesDir = get_env_str("HD_FILES_DIR");
        if (!compat.empty() && !filesDir.empty() && compat.rfind(filesDir, 0) == 0) {
            remove_tree(compat + "/pfx");
        }
        return 0;
    }
    if (verb != "run" && verb != "waitforexitandrun" && verb != "runinprefix") {
        OH_LOG_WARN(LOG_APP, "harmonydeck-proton: unknown verb '%{public}s'", verb.c_str());
        return 2;
    }
    if (spec.argv.size() < 3) {
        OH_LOG_WARN(LOG_APP, "harmonydeck-proton: missing command for verb '%{public}s'", verb.c_str());
        return 2;
    }
    // Skip Valve's slow Windows D3D driver query probe.
    for (size_t i = 2; i < spec.argv.size(); ++i) {
        if (spec.argv[i].find("d3ddriverquery") != std::string::npos) {
            OH_LOG_INFO(LOG_APP, "harmonydeck-proton: skipping d3ddriverquery probe");
            return 0;
        }
    }

    const std::string filesDir = get_env_str("HD_FILES_DIR");
    if (filesDir.empty()) {
        OH_LOG_ERROR(LOG_APP, "harmonydeck-proton: missing HD_FILES_DIR");
        return 1;
    }
    const std::string steamBase = filesDir + "/hd-steam";
    const std::string fexBase = get_env_str("HD_FEX_BASE", steamBase + "/fex");
    const std::string wineLoader = fexBase + "/layout/usr/lib/wine/wine64";
    const std::string wineServer = fexBase + "/layout/usr/lib/wine/wineserver64";
    const std::string wineDllPath = fexBase + "/rootfs/usr/lib/x86_64-linux-gnu/wine";
    const std::string vtestSock = get_env_str("HD_VTEST_SOCKET", steamBase + "/tmp/vtest.sock");
    const std::string audioSock = get_env_str("HD_AUDIO_SOCKET", steamBase + "/tmp/ohaudio.sock");
    const std::string fexServerSock = get_env_str("FEX_SERVERSOCKETPATH", steamBase + "/tmp/fex-server.sock");
    const std::string brokerSock = filesDir + "/" + HD_EXEC_SOCKET;

    std::string appId = get_env_str("SteamAppId");
    if (appId.empty()) appId = get_env_str("STEAM_COMPAT_APP_ID", "0");
    std::string compatData = get_env_str("STEAM_COMPAT_DATA_PATH", steamBase + "/compatdata/" + appId);
    std::string winePrefix = compatData + "/pfx";
    std::string runDir = compatData + "/hd_run";
    std::string logDir = compatData + "/logs";

    mkdir_p(winePrefix);
    mkdir_p(runDir + "/data/Server");
    mkdir_p(runDir + "/config");
    mkdir_p(logDir);
    mkdir_p(fexBase + "/rootfs/tmp");

    {
        std::string inv = "verb=" + verb + " appid=" + appId + " cwd=" + spec.cwd + " target=" + spec.argv[2] + "\n";
        write_all_file(logDir + "/proton_invocations.log", inv.data(), inv.size(), true);
        OH_LOG_INFO(LOG_APP, "Proton launch appid=%{public}s verb=%{public}s target=%{public}s cwd=%{public}s",
                    appId.c_str(), verb.c_str(), spec.argv[2].c_str(), spec.cwd.c_str());
    }

    seed_wine_prefix(fexBase, winePrefix);

    const std::string dxvkCacheDir = runDir + "/dxvk_cache";
    const std::string mesaCacheDir = runDir + "/mesa_cache";
    const std::string dxvkConfPath = runDir + "/dxvk.conf";
    mkdir_p(dxvkCacheDir);
    mkdir_p(mesaCacheDir);

    static const char kDxvkConf[] =
        "dxvk.enableStateCache = True\n"
        "dxvk.numCompilerThreads = 4\n"
        "dxgi.maxDeviceMemory = 4096\n"
        "dxgi.numBackBuffers = 4\n"
        "dxgi.maxFrameLatency = 3\n";
    write_all_file(dxvkConfPath, kDxvkConf, sizeof(kDxvkConf) - 1);

    const std::string xkbRoot = steamBase + "/sysroot_noble/usr/share/X11/xkb";
    const std::string vnPerf = get_env_str("HD_VN_PERF", "no_query_feedback");
    // Keep core TSO enabled with fast ARMv8.3 half-barrier LDAPR/STLR: turning
    // TSO completely off (TSOEnabled=0) causes lost-wakeup futex deadlocks in
    // Unity's lock-free GfxDeviceClient <-> UnityGfxDeviceWorker queue. Vector
    // and memcpy/memset TSO stay off for speed.
    const std::string tsoOpt = get_env_str("FEX_TSOENABLED", "1");
    std::string fexConfig =
        "{\n"
        "  \"Config\": {\n"
        "    \"Multiblock\": \"1\",\n"
        "    \"X87ReducedPrecision\": \"1\",\n"
        "    \"TSOEnabled\": \"" + tsoOpt + "\",\n"
        "    \"VectorTSOEnabled\": \"0\",\n"
        "    \"MemcpySetTSOEnabled\": \"0\",\n"
        "    \"HalfBarrierTSOEnabled\": \"1\"\n"
        "  }\n"
        "}\n";
    write_all_file(runDir + "/config/Config.json", fexConfig.data(), fexConfig.size());

    // Sanitize ARM64 glibc/Steam preload variables before entering OHOS musl FEX.
    for (const char *drop : {
             "LD_PRELOAD", "LD_LIBRARY_PATH", "LD_AUDIT", "GLIBC_TUNABLES",
             "OHOS_GLIBC_LD", "OHOS_PRELOAD_SO", "OHOS_LIBRARY_PATH", "OHOS_MAIN_EXE",
             "OHOS_EXEC_BROKER", "OHOS_STEAM_SYSROOT", "OHOS_STEAM_DATA_DIR", "OHOS_STEAM_TMP",
             "OHOS_WEBHELPER_FLAGS", "DD_WEBHELPER_ARGS", "OHOS_SPAWN_LOG", "OHOS_X11_ISOLATE",
             "LIBGL_ALWAYS_SOFTWARE", "GALLIUM_DRIVER", "LIBGL_DRIVERS_PATH", "VK_DRIVER_FILES",
             "MESA_DISK_CACHE_DISABLE", "MESA_SHADER_CACHE_DISABLE",
         }) {
        unsetenv(drop);
    }

    const std::string tmpDir = steamBase + "/tmp";
    mkdir_p(tmpDir);
    setenv("XDG_RUNTIME_DIR", filesDir.c_str(), 1);
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    setenv("DISPLAY", "", 1);
    setenv("XKB_CONFIG_ROOT", xkbRoot.c_str(), 1);
    setenv("TMPDIR", tmpDir.c_str(), 1);
    setenv("HOME", runDir.c_str(), 1);
    setenv("USER", "steamuser", 1);
    setenv("USERNAME", "steamuser", 1);
    setenv("LOGNAME", "steamuser", 1);
    setenv("FEX_ROOTFS", (fexBase + "/rootfs").c_str(), 1);
    setenv("FEX_APP_DATA_LOCATION", (runDir + "/data/").c_str(), 1);
    setenv("FEX_APP_CONFIG_LOCATION", (runDir + "/config/").c_str(), 1);
    setenv("FEX_SERVERSOCKETPATH", fexServerSock.c_str(), 1);
    setenv("FEX_SILENTLOG", "1", 1);
    setenv("FEX_OUTPUTLOG", "stderr", 1);
    setenv("FEX_MULTIBLOCK", "1", 1);
    setenv("FEX_X87REDUCEDPRECISION", "1", 1);
    setenv("FEX_TSOENABLED", tsoOpt.c_str(), 1);
    setenv("FEX_VECTORTSOENABLED", "0", 1);
    setenv("FEX_MEMCPYSETTSOENABLED", "0", 1);
    setenv("FEX_HALFBARRIERTSOENABLED", "1", 1);
    setenv("FEX_ENV", "LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so", 1);
    setenv("HD_FEX_BROKER", brokerSock.c_str(), 1);
    setenv("HD_FEX_LOG_DIR", spec.log_dir.c_str(), 1);

    setenv("WINEPREFIX", winePrefix.c_str(), 1);
    setenv("WINEARCH", "win64", 1);
    setenv("WINELOADER", wineLoader.c_str(), 1);
    setenv("WINESERVER", wineServer.c_str(), 1);
    setenv("WINEDLLPATH", wineDllPath.c_str(), 1);
    if (!getenv("WINEDLLOVERRIDES") || !*getenv("WINEDLLOVERRIDES")) {
        setenv("WINEDLLOVERRIDES",
               "d3d11,dxgi,d3d10core,d3d9=n,b;d3dcompiler_47=b,n;mmdevapi=b;winealsa=b;mscoree,mshtml=", 1);
    }
    setenv("OHAUDIO_SOCKET", audioSock.c_str(), 1);
    setenv("VTEST_SOCKET_NAME", vtestSock.c_str(), 1);
    setenv("VK_ICD_FILENAMES", "/usr/share/vulkan/icd.d/virtio_icd.json", 1);
    setenv("VK_LOADER_LAYERS_DISABLE", "~all~", 1);
    setenv("VN_DEBUG", "vtest,no_abort", 1);
    setenv("VN_PERF", vnPerf.c_str(), 1);
    setenv("MESA_SHADER_CACHE_DIR", mesaCacheDir.c_str(), 1);
    setenv("DXVK_STATE_CACHE_PATH", dxvkCacheDir.c_str(), 1);
    setenv("DXVK_CONFIG_FILE", dxvkConfPath.c_str(), 1);
    setenv("WINEHUA_DXVK_RELAXED_FEATURES", "1", 1);
    setenv("DXVK_WINEHUA_RELAXED_FEATURES", "1", 1);
    setenv("DXVK_WINEHUA_BATCH_MAPPED_FLUSH", "1", 1);
    setenv("DXVK_WINEHUA_COMMAND_QUERY_RESET", "1", 1);
    setenv("DXVK_WINEHUA_EMULATE_RGBA8_SNORM_RT", "auto", 1);
    setenv("DXVK_LOG_LEVEL", "warn", 1);

    // Pre-start persistent foreground wineserver64 so Wine never needs to daemonize.
    int wsSock = start_foreground_wineserver(brokerSock, spec.cwd, spec.log_dir, wineServer);
    if (wsSock >= 0) {
        setenv("HD_KEEP_OPEN_FD", std::to_string(wsSock).c_str(), 1);
        for (int i = 0; i < 60; ++i) {
            if (wineserver_socket_ready(winePrefix, tmpDir)) {
                OH_LOG_INFO(LOG_APP, "wineserver socket ready after %{public}dms", i * 50);
                break;
            }
            struct timespec ts{0, 50 * 1000 * 1000};
            nanosleep(&ts, nullptr);
        }
    }

    std::vector<std::string> fexArgs;
    fexArgs.reserve(spec.argv.size());
    fexArgs.emplace_back("FEX");
    fexArgs.emplace_back(wineLoader);
    for (size_t i = 2; i < spec.argv.size(); ++i) {
        fexArgs.emplace_back(spec.argv[i]);
    }

    const char *prog = strrchr(spec.argv[2].c_str(), '/');
    prctl(PR_SET_NAME, prog ? prog + 1 : spec.argv[2].c_str(), 0, 0, 0);

    int rc = run_fex_entry(fexArgs);
    OH_LOG_INFO(LOG_APP, "Proton FEX exit appid=%{public}s rc=%{public}d", appId.c_str(), rc);
    if (wsSock >= 0) close(wsSock);
    return rc;
}

} // namespace

extern "C" __attribute__((visibility("default")))
void Main(NativeChildProcess_Args args)
{
    // Disable OHOS musl fdsan: nativespawn leaves internal FILE* tags on low
    // FDs (e.g. fd 5) that collide with inherited/remapped guest descriptors.
    fdsan_set_error_level(FDSAN_ERROR_LEVEL_DISABLED);
    OH_QoS_SetThreadQoS(QOS_USER_INTERACTIVE);

    const char *path = args.entryParams;
    if (!path || path[0] != '/') {
        errno = EINVAL;
        fail("expected absolute fex spec path in entryParams");
    }

    const pid_t pid = getpid();
    OH_LOG_INFO(LOG_APP, "FEX NCP Main pid=%{public}d ppid=%{public}d spec=%{public}s",
                pid, getppid(), path);
    FexSpec spec = load_spec(path);
    OH_LOG_INFO(LOG_APP, "FEX NCP pid=%{public}d magic=%{public}s argc=%{public}zu a0=%{public}s a1=%{public}s a2=%{public}s",
                pid, spec.magic.c_str(), spec.argv.size(),
                spec.argv.size() > 0 ? spec.argv[0].c_str() : "",
                spec.argv.size() > 1 ? spec.argv[1].c_str() : "",
                spec.argv.size() > 2 ? spec.argv[2].c_str() : "");
    mark_bootstrap_fds();

    NativeChildProcess_Fd *handoff = args.fdList.head;
    if (handoff && strcmp(handoff->fdName, HD_EXEC_HANDOFF_FD) == 0) {
        restore_guest_fds(handoff->fd);
    } else {
        int log_fd = -1;
        for (NativeChildProcess_Fd *item = handoff; item; item = item->next) {
            if (strcmp(item->fdName, HD_NCP_LOG_FD) == 0) log_fd = item->fd;
        }
        if (log_fd >= 0) {
            redirect_guest_log(log_fd, spec.log_dir, pid);
        }
    }

    if (chdir(spec.cwd.c_str()) < 0) {
        OH_LOG_WARN(LOG_APP, "chdir(%{public}s) failed errno=%{public}d", spec.cwd.c_str(), errno);
    }

    apply_environment(spec.env);

    int rc = 125;
    if (spec.magic == HD_FEX_SERVER_MAGIC) {
        prctl(PR_SET_NAME, "FEXServer", 0, 0, 0);
        rc = run_fex_server_entry(spec.argv);
    } else if (spec.magic == HD_PROTON_EXEC_MAGIC) {
        rc = run_proton(spec);
    } else {
        const std::string &target = spec.argv.size() > 1 ? spec.argv[1] : spec.argv[0];
        const char *slash = strrchr(target.c_str(), '/');
        prctl(PR_SET_NAME, slash ? slash + 1 : target.c_str(), 0, 0, 0);
        rc = run_fex_entry(spec.argv);
    }
    OH_LOG_INFO(LOG_APP, "FEX NCP exit pid=%{public}d magic=%{public}s rc=%{public}d",
                pid, spec.magic.c_str(), rc);
    _exit(rc & 0xff);
}
