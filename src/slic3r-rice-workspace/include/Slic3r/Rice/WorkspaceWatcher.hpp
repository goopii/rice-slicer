#pragma once

#include "Slic3r/Rice/WorkspaceConfig.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

namespace Slic3r::Rice {

/// Watches models/, projects/, and sliced/ recursively (via inotify on Linux,
/// with periodic fallback on other platforms) and invokes a debounced callback
/// when filesystem changes settle.
class WorkspaceWatcher
{
public:
    using ChangeCallback = std::function<void()>;

    WorkspaceWatcher() = default;
    ~WorkspaceWatcher();

    WorkspaceWatcher(const WorkspaceWatcher&)            = delete;
    WorkspaceWatcher& operator=(const WorkspaceWatcher&) = delete;

    bool start(
        const WorkspaceConfig& config,
        ChangeCallback on_change,
        std::chrono::milliseconds debounce = std::chrono::milliseconds{250}
    );

    void stop();
    bool is_running() const { return m_running.load(); }

private:
    void run_loop();

private:
    WorkspaceConfig m_config;
    ChangeCallback m_on_change;
    std::chrono::milliseconds m_debounce{250};
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

} // namespace Slic3r::Rice
