// Backend communicator - manages pipe-based communication with Python backend
#include "backend.h"

#include <iostream>
#include <unistd.h>
#include <fcntl.h>
#include <cstring>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <climits>
#include <cstdlib>
#include <algorithm>
#include <string>
#include <sys/prctl.h>
#include <sys/wait.h>

// Fix: added #include <csignal> above

namespace {

bool path_exists(const std::string& path) {
    return access(path.c_str(), F_OK) == 0;
}

// Project root: GAMESTAT_ROOT if set, otherwise derived from the location of this
// executable (<root>/front/build/game_stat_overlay), so it can be started from anywhere.
std::string project_root() {
    const char* env = std::getenv("GAMESTAT_ROOT");
    if (env && *env) return env;

    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return ".";
    std::string path(buf, static_cast<size_t>(n));
    for (int i = 0; i < 3; ++i) {   // strip: executable, build/, front/
        const size_t pos = path.find_last_of('/');
        if (pos == std::string::npos) return ".";
        path.erase(pos);
    }
    return path;
}

}  // namespace

// Constructor - initializes pipe FDs
BackendCommunicator::BackendCommunicator() {
    pipe_fds_[0] = -1;
    pipe_fds_[1] = -1;
    backend_process_ = 0;
}

BackendCommunicator::~BackendCommunicator() {
    stop();
}

bool BackendCommunicator::create_pipe() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (pipe_fds_[0] >= 0) {
        close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }

    int fds[2] = {-1, -1};
    if (pipe(fds) != 0) {
        perror("Failed to create pipe");
        return false;
    }

    int flags = fcntl(fds[0], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
    }
    flags = fcntl(fds[1], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fds[1], F_SETFL, flags | O_NONBLOCK);
    }

    pipe_fds_[0] = fds[0];
    pipe_fds_[1] = fds[1];
    return true;
}

void BackendCommunicator::close_pipe_read() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (pipe_fds_[0] >= 0) {
        close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
}

void BackendCommunicator::close_pipe_write() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }
}

void BackendCommunicator::close_pipe() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (pipe_fds_[0] >= 0) {
        close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }
}

void BackendCommunicator::reset_telemetry() {
    std::lock_guard<std::mutex> lock(mutex_);
    data_ = TelemetryData{};
}

bool BackendCommunicator::is_stop_requested() const {
    return stop_requested_.load();
}

void BackendCommunicator::reap_backend() {
    pid_t pid = 0;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        pid = backend_process_;
    }
    if (pid <= 0) {
        return;
    }

    int status = 0;
    while (true) {
        pid_t result = waitpid(pid, &status, 0);
        if (result == pid) {
            break;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        break;
    }

    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (backend_process_ == pid) {
        backend_process_ = 0;
    }
}

void BackendCommunicator::terminate_backend() {
    pid_t pid = 0;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        pid = backend_process_;
    }
    if (pid <= 0) {
        return;
    }

    ::kill(pid, SIGTERM);

    bool exited = false;
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        pid_t result = waitpid(pid, &status, WNOHANG);
        if (result == pid) {
            exited = true;
            break;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result < 0) {
            exited = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!exited) {
        ::kill(pid, SIGKILL);
        while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
        }
    }

    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (backend_process_ == pid) {
        backend_process_ = 0;
    }
}

// Start - launches the backend process and starts the read thread
bool BackendCommunicator::start() {
    std::thread failed_worker;
    {
        std::unique_lock<std::mutex> lock(lifecycle_mutex_);
        if (thread_active_) {
            return true;
        }
        if (worker_thread_.joinable()) {
            // Previous worker exited (for example after restart limit was reached); join it before starting a new one.
            std::thread old = std::move(worker_thread_);
            lock.unlock();
            old.join();
            lock.lock();
        }

        stop_requested_ = false;
        startup_done_ = false;
        startup_ok_ = false;
        status_ = BackendStatus::Running;
        restart_deadline_ = {};
        thread_active_ = true;

        worker_thread_ = std::thread(&BackendCommunicator::worker_loop, this);

        // Wait briefly for first telemetry, but do not fail on slow startup.
        // Return false only when the backend exits before becoming ready.
        lifecycle_cv_.wait_for(lock, std::chrono::seconds(2), [this]() { return startup_done_; });
        const bool done = startup_done_;
        const bool ok = startup_ok_;

        if (done && !ok) {
            stop_requested_ = true;
            lifecycle_cv_.notify_all();
            if (worker_thread_.joinable()) {
                failed_worker = std::move(worker_thread_);
            }
            thread_active_ = false;
        } else {
            if (!done) {
                std::cerr << "Backend started, waiting for first telemetry..." << std::endl;
            }
            return true;
        }
    }

    close_pipe_read();
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (backend_process_ > 0) {
            ::kill(backend_process_, SIGTERM);
        }
    }

    if (failed_worker.joinable()) {
        failed_worker.join();
    }

    terminate_backend();
    close_pipe();

    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        stop_requested_ = false;
        startup_done_ = false;
        startup_ok_ = false;
    }
    return false;
}

void BackendCommunicator::stop() {
    std::thread worker;
    pid_t pid = 0;

    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        stop_requested_ = true;
        pid = backend_process_;
        if (worker_thread_.joinable()) {
            worker = std::move(worker_thread_);
        }
        thread_active_ = false;
    }
    lifecycle_cv_.notify_all();

    // Closing the read end unblocks the worker if it is waiting in read().
    close_pipe_read();
    if (pid > 0) {
        ::kill(pid, SIGTERM);
    }

    if (worker.joinable()) {
        worker.join();
    }

    terminate_backend();
    close_pipe();

    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        stop_requested_ = false;
        startup_done_ = false;
        startup_ok_ = false;
    }
}

bool BackendCommunicator::has_new_data() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.last_update > 0.0;
}

TelemetryData BackendCommunicator::get_telemetry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_;
}

double BackendCommunicator::get_age() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.last_update > 0.0
        ? std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count() - data_.last_update
        : 0.0;
}

bool BackendCommunicator::is_available() const {
    std::lock_guard<std::mutex> lock(mutex_);
    // Check if any data source has available data
    return data_.cpu.available || data_.ram.is_available || data_.gpu.available;
}

BackendStatusSnapshot BackendCommunicator::get_status() const {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    BackendStatusSnapshot snapshot;
    snapshot.status = status_;
    snapshot.restart_deadline = restart_deadline_;
    return snapshot;
}

bool BackendCommunicator::read_loop() {
    char buffer[4096];
    std::string pending;
    bool got_telemetry = false;

    while (!is_stop_requested()) {
        int read_fd = -1;
        {
            std::lock_guard<std::mutex> lock(lifecycle_mutex_);
            read_fd = pipe_fds_[0];
        }
        if (read_fd < 0) {
            break;
        }

        ssize_t bytes_read = read(read_fd, buffer, sizeof(buffer));

        if (bytes_read > 0) {
            pending.append(buffer, static_cast<size_t>(bytes_read));

            while (true) {
                size_t start_pos = pending.find('{');
                if (start_pos == std::string::npos) {
                    pending.clear();
                    break;
                }

                if (start_pos > 0) {
                    pending.erase(0, start_pos);
                }

                int depth = 0;
                size_t end_pos = std::string::npos;
                for (size_t i = 0; i < pending.size(); ++i) {
                    if (pending[i] == '{') depth++;
                    else if (pending[i] == '}') {
                        depth--;
                        if (depth == 0) {
                            end_pos = i + 1;
                            break;
                        }
                    }
                }

                if (end_pos == std::string::npos) {
                    if (pending.size() > 1024 * 1024) {
                        pending.clear();
                    }
                    break;
                }

                std::string json_str = pending.substr(0, end_pos);
                pending.erase(0, end_pos);
                if (parse_telemetry(json_str) && !got_telemetry) {
                    got_telemetry = true;
                    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                    status_ = BackendStatus::Running;
                    restart_deadline_ = {};
                    if (!startup_done_) {
                        startup_ok_ = true;
                        startup_done_ = true;
                    }
                    lifecycle_cv_.notify_all();
                }
            }
        } else if (bytes_read == 0) {
            // EOF: backend closed its stdout (normal shutdown or crash).
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } else if (errno == EBADF) {
            // Pipe was closed (likely during shutdown).
            break;
        } else {
            break;
        }
    }

    return got_telemetry;
}

bool BackendCommunicator::launch_backend() {
    // Locate the backend relative to the project root (no fixed install path)
    const std::string root = project_root();
    const std::string script = root + "/back/main.py";
    if (!path_exists(script)) {
        std::cerr << "Backend not found: " << script
                  << " (set GAMESTAT_ROOT to the project folder)" << std::endl;
        return false;
    }
    // Prefer the project's virtual environment, fall back to the system python3
    std::string python = root + "/back/.venv/bin/python";
    if (!path_exists(python)) python = root + "/.venv/bin/python";
    if (!path_exists(python)) python = "python3";

    int read_fd = -1;
    int write_fd = -1;
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (stop_requested_) {
            return false;
        }
        read_fd = pipe_fds_[0];
        write_fd = pipe_fds_[1];
    }
    if (read_fd < 0 || write_fd < 0) {
        std::cerr << "Backend pipe is not available" << std::endl;
        return false;
    }

    const pid_t parent_pid = getpid();
    pid_t child = fork();
    if (child < 0) {
        perror("Failed to fork");
        return false;
    }
    if (child == 0) {
        // Die together with the overlay: otherwise a crashed overlay leaves the backend
        // running and holding the capture socket.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent_pid) _exit(1);   // parent already gone

        if (dup2(write_fd, STDOUT_FILENO) < 0) {
            perror("dup2 failed");
            _exit(1);
        }
        if (read_fd >= 0) close(read_fd);
        if (write_fd >= 0) close(write_fd);
        setenv("PYTHONUNBUFFERED", "1", 1);

        char* args[] = {
            (char*)python.c_str(),
            (char*)"-u",
            (char*)script.c_str(),
            nullptr
        };

        execvp(args[0], args);   // searches PATH when the interpreter is plain "python3"
        perror("execvp failed");
        _exit(1);
    }

    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (stop_requested_) {
            backend_process_ = child;
            // stop() will handle termination/reaping, but make sure the child is not left running.
        } else {
            backend_process_ = child;
        }
    }

    close_pipe_write();

    if (is_stop_requested()) {
        // Stop was requested around launch; terminate the newly started child.
        ::kill(child, SIGTERM);
        int status = 0;
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (backend_process_ == child) {
            backend_process_ = 0;
        }
        return false;
    }

    return true;
}

void BackendCommunicator::worker_loop() {
    constexpr int kMaxConsecutiveFailures = 5;
    constexpr int kMaxBackoffMs = 16000;
    constexpr auto kStableUptime = std::chrono::seconds(60);
    int consecutive_failures = 0;
    bool initial_startup = true;

    struct ActiveGuard {
        BackendCommunicator* self;
        ~ActiveGuard() {
            std::lock_guard<std::mutex> lock(self->lifecycle_mutex_);
            self->thread_active_ = false;
            self->lifecycle_cv_.notify_all();
        }
    } active_guard{this};

    while (!is_stop_requested()) {
        if (!create_pipe()) {
            if (initial_startup) {
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                startup_ok_ = false;
                startup_done_ = true;
                lifecycle_cv_.notify_all();
                return;
            }
            // Fall through to retry handling below.
        } else if (!launch_backend()) {
            close_pipe();
            if (initial_startup) {
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                startup_ok_ = false;
                startup_done_ = true;
                lifecycle_cv_.notify_all();
                return;
            }
            // Fall through to retry handling below.
        } else {
            {
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                std::cerr << "Backend launched, process ID: " << backend_process_ << std::endl;
            }

            const auto launch_time = std::chrono::steady_clock::now();
            const bool got_telemetry = read_loop();

            // read_loop returned: either stop requested or backend disconnected.
            close_pipe_read();

            if (is_stop_requested()) {
                return;
            }

            // Unexpected backend termination/disconnect: reap child and invalidate stale telemetry.
            reap_backend();
            close_pipe();
            reset_telemetry();

            const auto run_duration = std::chrono::steady_clock::now() - launch_time;
            // Reset only after the backend has been stable for a full session: alive long enough
            // and valid telemetry was received during that period.
            if (got_telemetry && run_duration >= kStableUptime) {
                consecutive_failures = 0;
            }

            if (initial_startup && !got_telemetry) {
                // Preserve startup behavior: initial backend exited before sending telemetry.
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                std::cerr << "Backend exited before sending telemetry" << std::endl;
                startup_ok_ = false;
                startup_done_ = true;
                lifecycle_cv_.notify_all();
                return;
            }

            initial_startup = false;

            if (consecutive_failures >= kMaxConsecutiveFailures) {
                std::cerr << "Backend restart limit reached; giving up on automatic restart" << std::endl;
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                if (!stop_requested_) {
                    status_ = BackendStatus::PermanentlyFailed;
                }
                return;
            }

            const int delay_ms = std::min(1000 * (1 << std::min(consecutive_failures, 4)), kMaxBackoffMs);
            ++consecutive_failures;
            const auto restart_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
            {
                std::lock_guard<std::mutex> lock(lifecycle_mutex_);
                status_ = BackendStatus::Restarting;
                restart_deadline_ = restart_deadline;
            }
            std::cerr << "Backend terminated unexpectedly, restarting in " << delay_ms << " ms (attempt "
                      << consecutive_failures << "/" << kMaxConsecutiveFailures << ")" << std::endl;

            std::unique_lock<std::mutex> lock(lifecycle_mutex_);
            lifecycle_cv_.wait_until(lock, restart_deadline,
                                     [this]() { return stop_requested_.load(); });
            if (stop_requested_.load()) {
                return;
            }
            continue;
        }

        if (is_stop_requested()) {
            return;
        }

        // Pipe creation or launch failed after initial startup.
        reset_telemetry();
        if (consecutive_failures >= kMaxConsecutiveFailures) {
            std::cerr << "Backend restart limit reached; giving up on automatic restart" << std::endl;
            std::lock_guard<std::mutex> lock(lifecycle_mutex_);
            if (!stop_requested_) {
                status_ = BackendStatus::PermanentlyFailed;
            }
            return;
        }

        const int delay_ms = std::min(1000 * (1 << std::min(consecutive_failures, 4)), kMaxBackoffMs);
        ++consecutive_failures;
        const auto restart_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms);
        {
            std::lock_guard<std::mutex> lock(lifecycle_mutex_);
            status_ = BackendStatus::Restarting;
            restart_deadline_ = restart_deadline;
        }
        std::cerr << "Backend launch failed, retrying in " << delay_ms << " ms (attempt "
                  << consecutive_failures << "/" << kMaxConsecutiveFailures << ")" << std::endl;

        std::unique_lock<std::mutex> lock(lifecycle_mutex_);
        lifecycle_cv_.wait_until(lock, restart_deadline,
                                 [this]() { return stop_requested_.load(); });
        if (stop_requested_.load()) {
            return;
        }
    }
}

bool BackendCommunicator::parse_telemetry(const std::string& json_str) {
    try {
        auto j = nlohmann::json::parse(json_str);

        // The render thread reads data_ through get_telemetry(), so write it under the lock
        std::lock_guard<std::mutex> lock(mutex_);

        // Parse CPU data
        if (j.contains("cpu") && j["cpu"].is_object()) {
            auto& cpu = j["cpu"];
            if (cpu.contains("temp") && cpu["temp"].is_number()) {
                data_.cpu.temperature = static_cast<float>(cpu["temp"].get<double>());
            }
            if (cpu.contains("usage") && cpu["usage"].is_number()) {
                data_.cpu.usage = static_cast<float>(cpu["usage"].get<double>());
            }
            data_.cpu.available = true;
        }

        // Parse RAM data
        if (j.contains("ram") && j["ram"].is_object()) {
            auto& ram = j["ram"];
            if (ram.contains("total") && ram["total"].is_number()) {
                data_.ram.total = static_cast<float>(ram["total"].get<double>());
            }
            if (ram.contains("used") && ram["used"].is_number()) {
                data_.ram.used = static_cast<float>(ram["used"].get<double>());
            }
            if (ram.contains("available") && ram["available"].is_number()) {
                data_.ram.available = static_cast<float>(ram["available"].get<double>());
            }
            if (ram.contains("percent") && ram["percent"].is_number()) {
                data_.ram.usage = static_cast<float>(ram["percent"].get<double>());
            }
            data_.ram.is_available = true;
        }

        // Parse GPU data
        if (j.contains("gpu") && j["gpu"].is_object()) {
            auto& gpu = j["gpu"];

            // GPU name
            if (gpu.contains("name") && gpu["name"].is_string()) {
                data_.gpu.name = gpu["name"].get<std::string>();
            }

            // GPU temperature
            if (gpu.contains("temp") && gpu["temp"].is_number()) {
                data_.gpu.temperature = static_cast<float>(gpu["temp"].get<double>());
            }

            // GPU usage
            if (gpu.contains("usage") && gpu["usage"].is_number()) {
                data_.gpu.usage = static_cast<float>(gpu["usage"].get<double>());
            }

            // VRAM data
            if (gpu.contains("vram") && gpu["vram"].is_object()) {
                auto& vram = gpu["vram"];
                if (vram.contains("total") && vram["total"].is_number()) {
                    data_.gpu.vram_total = static_cast<float>(vram["total"].get<double>());
                }
                if (vram.contains("used") && vram["used"].is_number()) {
                    data_.gpu.vram_used = static_cast<float>(vram["used"].get<double>());
                }
                if (vram.contains("free") && vram["free"].is_number()) {
                    data_.gpu.vram_free = static_cast<float>(vram["free"].get<double>());
                }
                if (vram.contains("percent") && vram["percent"].is_number()) {
                    data_.gpu.vram_usage = static_cast<float>(vram["percent"].get<double>());
                }
            }

            // GPU memory controller utilization
            if (gpu.contains("memory_usage") && gpu["memory_usage"].is_number()) {
                data_.gpu.memory_controller = static_cast<float>(gpu["memory_usage"].get<double>());
            }

            // GPU graphics clock
            if (gpu.contains("clock") && gpu["clock"].is_number()) {
                data_.gpu.graphics_clock = static_cast<float>(gpu["clock"].get<double>());
            }

            // GPU power consumption
            if (gpu.contains("power") && gpu["power"].is_number()) {
                data_.gpu.power = static_cast<float>(gpu["power"].get<double>());
            }

            data_.gpu.available = true;
        }

        // Parse FPS data. Rebuilt on every packet so a null / unavailable metric
        // never keeps showing a previous value.
        {
            FpsTelemetry fps;
            if (j.contains("fps") && j["fps"].is_object()) {
                auto& f = j["fps"];
                fps.available = f.contains("available") && f["available"].is_boolean() &&
                                f["available"].get<bool>();
                if (fps.available) {
                    auto read = [&f](const char* key) -> std::optional<float> {
                        if (f.contains(key) && f[key].is_number()) {
                            return static_cast<float>(f[key].get<double>());
                        }
                        return std::nullopt;  // null or missing
                    };
                    fps.fps                = read("fps");
                    fps.average_fps        = read("average_fps");
                    fps.frame_time_ms      = read("frame_time_ms");
                    fps.p99_frame_time_ms  = read("p99_frame_time_ms");
                    fps.p999_frame_time_ms = read("p999_frame_time_ms");
                    fps.fps_1_low          = read("fps_1_low");
                    fps.fps_01_low         = read("fps_01_low");
                }
            }
            data_.fps = fps;
        }

        // Parse display config (built by config.py in the backend). Rebuilt on every packet,
        // so edits to the config file apply live; a missing object means "show everything".
        {
            DisplayConfig cfg;
            if (j.contains("config") && j["config"].is_object()) {
                auto& c = j["config"];
                struct Entry { const char* key; bool* field; };
                const Entry entries[] = {
                    {"cpu-temp", &cfg.cpu_temp}, {"cpu-use", &cfg.cpu_use}, {"ram-use", &cfg.ram_use},
                    {"gpu-temp", &cfg.gpu_temp}, {"gpu-use", &cfg.gpu_use}, {"vram", &cfg.vram},
                    {"fps", &cfg.fps},
                    {"fps-history", &cfg.fps_history},
                    {"gpu-power", &cfg.gpu_power}, {"gpu-clock", &cfg.gpu_clock},
                    {"gpu-mem-ctrl", &cfg.gpu_mem_ctrl},
                };
                for (const Entry& e : entries) {
                    if (c.contains(e.key) && c[e.key].is_boolean()) *e.field = c[e.key].get<bool>();
                }
                if (c.contains("position") && c["position"].is_string()) {
                    const std::string v = c["position"].get<std::string>();
                    if      (v == "top-left")     cfg.position = OverlayPosition::TopLeft;
                    else if (v == "top-right")    cfg.position = OverlayPosition::TopRight;
                    else if (v == "bottom-right") cfg.position = OverlayPosition::BottomRight;
                    else if (v == "bottom-left")  cfg.position = OverlayPosition::BottomLeft;
                }
            }
            data_.config = cfg;
        }

        // Update timestamp
        auto now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        data_.last_update = now;

        return true;

    } catch (const nlohmann::json::parse_error& e) {
        return false;
    } catch (const std::exception& e) {
        std::cerr << "Telemetry parse error: " << e.what() << std::endl;
        return false;
    }
}