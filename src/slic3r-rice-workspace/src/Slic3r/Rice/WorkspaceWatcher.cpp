#include "Slic3r/Rice/WorkspaceWatcher.hpp"

#include <chrono>
#include <filesystem>
#include <unordered_map>

#ifdef __linux__
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace Slic3r::Rice {

namespace fs = std::filesystem;

WorkspaceWatcher::~WorkspaceWatcher()
{
    stop();
}

bool WorkspaceWatcher::start(
    const WorkspaceConfig& config,
    ChangeCallback on_change,
    std::chrono::milliseconds debounce
)
{
    stop();
    if (!config.is_configured() || !on_change) {
        return false;
    }

    m_config    = config;
    m_on_change = std::move(on_change);
    m_debounce  = debounce;
    m_running.store(true);
    m_thread = std::thread([this]() { run_loop(); });
    return true;
}

void WorkspaceWatcher::stop()
{
    if (m_running.exchange(false)) {
        if (m_thread.joinable()) {
            m_thread.join();
        }
    }
}

void WorkspaceWatcher::run_loop()
{
#ifdef __linux__
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) {
        return;
    }

    constexpr uint32_t kMask =
        IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_CREATE | IN_DELETE | IN_DELETE_SELF;

    std::unordered_map<int, fs::path> wd_to_path;

    auto add_dir_recursive = [&](const fs::path& root) {
        auto add_one = [&](const fs::path& dir) {
            int wd = inotify_add_watch(fd, dir.c_str(), kMask);
            if (wd >= 0) {
                wd_to_path[wd] = dir;
            }
        };

        std::error_code ec;
        if (!fs::exists(root, ec) || !fs::is_directory(root, ec)) {
            return;
        }
        add_one(root);
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) {
                add_one(it->path());
            }
        }
    };

    add_dir_recursive(m_config.models_dir());
    add_dir_recursive(m_config.projects_dir());
    add_dir_recursive(m_config.sliced_dir());

    bool dirty = false;
    auto last_event = std::chrono::steady_clock::now();

    alignas(struct inotify_event) char buf[8192];

    while (m_running.load()) {
        struct pollfd pfd{};
        pfd.fd     = fd;
        pfd.events = POLLIN;

        const int timeout_ms = dirty ? 50 : 150;
        const int rc         = poll(&pfd, 1, timeout_ms);
        if (rc > 0 && (pfd.revents & POLLIN)) {
            for (;;) {
                ssize_t len = read(fd, buf, sizeof(buf));
                if (len <= 0) {
                    break;
                }
                ssize_t offset = 0;
                while (offset < len) {
                    const auto* ev = reinterpret_cast<const struct inotify_event*>(buf + offset);
                    offset += static_cast<ssize_t>(sizeof(struct inotify_event) + ev->len);

                    if (ev->len > 0) {
                        std::string name(ev->name);
                        // Ignore temporary files being written atomically
                        if (!name.empty() && name[0] != '.' &&
                            name.find(".rice_tmp") == std::string::npos)
                        {
                            if ((ev->mask & IN_ISDIR) && (ev->mask & (IN_CREATE | IN_MOVED_TO))) {
                                auto it = wd_to_path.find(ev->wd);
                                if (it != wd_to_path.end()) {
                                    add_dir_recursive(it->second / name);
                                }
                            }
                            dirty      = true;
                            last_event = std::chrono::steady_clock::now();
                        }
                    }
                }
            }
        }

        if (dirty && (std::chrono::steady_clock::now() - last_event) >= m_debounce) {
            dirty = false;
            if (m_on_change && m_running.load()) {
                m_on_change();
            }
        }
    }

    close(fd);
#else
    while (m_running.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
#endif
}

} // namespace Slic3r::Rice
