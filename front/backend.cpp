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

// Constructor - initializes pipe FDs and sets non-blocking mode
BackendCommunicator::BackendCommunicator() {
    pipe_fds_[0] = -1;
    pipe_fds_[1] = -1;
    if (pipe(pipe_fds_) != 0) {
        perror("Failed to create pipe");
        pipe_fds_[0] = -1;
        pipe_fds_[1] = -1;
        return;
    }
    int flags = fcntl(pipe_fds_[0], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(pipe_fds_[0], F_SETFL, flags | O_NONBLOCK);
    }
    flags = fcntl(pipe_fds_[1], F_GETFL, 0);
    if (flags >= 0) {
        fcntl(pipe_fds_[1], F_SETFL, flags | O_NONBLOCK);
    }
    backend_process_ = 0;
}

BackendCommunicator::~BackendCommunicator() {
    stop();
}

// Start - launches the backend process and starts the read thread
bool BackendCommunicator::start() {
    if (worker_thread_.joinable()) {
        return true;
    }
    if (pipe_fds_[0] < 0) {
        std::cerr << "Backend pipe is not available" << std::endl;
        return false;
    }

    running_ = true;
    if (!launch_backend()) {
        std::cerr << "Failed to launch backend" << std::endl;
        running_ = false;
        return false;
    }
    std::cerr << "Backend launched, process ID: " << backend_process_ << std::endl;

    worker_thread_ = std::thread(&BackendCommunicator::read_loop, this);

    // Wait briefly for first telemetry, but do not fail on slow startup.
    // Return false only when the backend exits before becoming ready.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (has_new_data()) {
            return true;
        }

        if (backend_process_ > 0) {
            int status = 0;
            pid_t result = waitpid(backend_process_, &status, WNOHANG);
            if (result == backend_process_) {
                std::cerr << "Backend exited before sending telemetry (status " << status << ")" << std::endl;
                backend_process_ = 0;
                stop();
                return false;
            }
            if (result < 0 && errno != EINTR) {
                std::cerr << "Failed to check backend process status" << std::endl;
                stop();
                return false;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (!has_new_data()) {
        std::cerr << "Backend started, waiting for first telemetry..." << std::endl;
    }
    return true;
}

void BackendCommunicator::stop() {
    running_ = false;

    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    if (pipe_fds_[0] >= 0) {
        close(pipe_fds_[0]);
        pipe_fds_[0] = -1;
    }
    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }

    if (backend_process_ > 0) {
        ::kill(backend_process_, SIGTERM);

        // Give the backend a moment to exit cleanly, then force it if needed.
        bool exited = false;
        for (int i = 0; i < 20; ++i) {
            int status = 0;
            pid_t result = waitpid(backend_process_, &status, WNOHANG);
            if (result == backend_process_) {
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
            ::kill(backend_process_, SIGKILL);
            while (waitpid(backend_process_, nullptr, 0) < 0 && errno == EINTR) {
            }
        }

        backend_process_ = 0;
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

void BackendCommunicator::read_loop() {
    char buffer[4096];
    std::string pending;

    while (running_) {
        ssize_t bytes_read = read(pipe_fds_[0], buffer, sizeof(buffer));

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
                parse_telemetry(json_str);
            }
        } else if (bytes_read == 0) {
            running_ = false;
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } else if (errno == EBADF) {
            break;
        } else {
            running_ = false;
            break;
        }
    }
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

    const pid_t parent_pid = getpid();
    backend_process_ = fork();
    if (backend_process_ < 0) {
        perror("Failed to fork");
        return false;
    }
    if (backend_process_ == 0) {
        // Die together with the overlay: otherwise a crashed overlay leaves the backend
        // running and holding the capture socket.
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent_pid) _exit(1);   // parent already gone

        if (dup2(pipe_fds_[1], STDOUT_FILENO) < 0) {
            perror("dup2 failed");
            _exit(1);
        }
        if (pipe_fds_[0] >= 0) close(pipe_fds_[0]);
        if (pipe_fds_[1] >= 0) close(pipe_fds_[1]);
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

    if (pipe_fds_[1] >= 0) {
        close(pipe_fds_[1]);
        pipe_fds_[1] = -1;
    }
    return true;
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