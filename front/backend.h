#pragma once

#include <string>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <queue>
#include <variant>
#include <optional>
#include <csignal>
#include <chrono>
#include "nlohmann/json.hpp"

// JSON telemetry data structures and backend communicator

// Forward declaration for telemetry data structures
struct CpuTelemetry;
struct RamTelemetry;
struct GpuTelemetry;
struct FpsTelemetry;

// ----- Telemetry Data Structures -----

// CPU metrics
struct CpuTelemetry {
    float temperature = 0.0f;       // in Celsius, 0 = unavailable
    float usage = 0.0f;             // in percent, 0-100
    bool available = false;
};

// RAM metrics
struct RamTelemetry {
    float total = 0.0f;             // in GB
    float used = 0.0f;              // in GB
    float available = 0.0f;         // in GB
    float usage = 0.0f;             // in percent, 0-100
    bool is_available = false;
};

// GPU metrics
struct GpuTelemetry {
    std::string provider;                    // "nvidia", "intel", or empty
    std::string name;
    std::optional<float> temperature;        // in Celsius
    std::optional<float> usage;              // in percent, 0-100
    std::optional<float> vram_total;         // in GB
    std::optional<float> vram_used;          // in GB
    std::optional<float> vram_free;          // in GB
    std::optional<float> vram_usage;         // in percent, 0-100
    std::optional<float> memory_controller;  // in percent, 0-100
    std::optional<float> graphics_clock;     // in MHz
    std::optional<float> power;              // in Watts
    bool available = false;
};

// FPS / frame-time metrics (from the backend's "fps" object).
// Each metric is std::nullopt when the backend reports it as null or unavailable.
struct FpsTelemetry {
    bool available = false;                 // backend "available" flag
    std::optional<float> fps;               // instantaneous FPS
    std::optional<float> average_fps;       // average FPS over the analyzer window
    std::optional<float> frame_time_ms;     // last frame time in ms
    std::optional<float> p99_frame_time_ms; // 99th percentile frame time in ms
    std::optional<float> p999_frame_time_ms;// 99.9th percentile frame time in ms
    std::optional<float> fps_1_low;         // 1% low FPS
    std::optional<float> fps_01_low;        // 0.1% low FPS
};

// Screen corner the overlay is anchored to.
enum class OverlayPosition { TopLeft, TopRight, BottomRight, BottomLeft };

// Which metrics are shown and where. Sent by the backend (config.py);
// everything is on by default.
struct DisplayConfig {
    bool cpu_temp = true;
    bool cpu_use  = true;
    bool ram_use  = true;
    bool gpu_temp = true;
    bool gpu_use  = true;
    bool vram     = true;
    bool gpu_power    = true;
    bool gpu_clock    = true;
    bool gpu_mem_ctrl = true;
    bool fps      = true;
    bool fps_history = true;
    OverlayPosition position = OverlayPosition::TopLeft;
};

// ----- Overall Telemetry Container -----

// Container holding the latest CPU, RAM, and GPU telemetry data

// Container for CPU, RAM, and GPU telemetry data received from the backend
struct TelemetryData {
    CpuTelemetry cpu;
    RamTelemetry ram;
    GpuTelemetry gpu;
    FpsTelemetry fps;
    DisplayConfig config;   // what to show / where (from the backend's "config" object)
    double last_update{0.0};  // timestamp of last successful update
};

enum class BackendStatus {
    Running,
    Restarting,
    PermanentlyFailed
};

struct BackendStatusSnapshot {
    BackendStatus status = BackendStatus::Running;
    std::chrono::steady_clock::time_point restart_deadline{};
};

// ----- Backend Communication Class -----

// Handles communication with the Python backend process via pipe,
// and parses the JSON telemetry it prints.
class BackendCommunicator {
public:
    BackendCommunicator();
    ~BackendCommunicator();

    // Start the backend process and communication thread
    bool start();

    // Stop the backend process and communication thread
    void stop();

    // Check if new telemetry is available
    bool has_new_data() const;

    // Get the latest telemetry data (thread-safe, copies data)
    TelemetryData get_telemetry() const;

    // Get time since last update in seconds
    double get_age() const;

    // Check if any data is available
    bool is_available() const;

    // Get backend recovery status (thread-safe)
    BackendStatusSnapshot get_status() const;

private:
    // Serializes backend process and thread lifecycle operations.
    mutable std::mutex lifecycle_mutex_;
    std::condition_variable lifecycle_cv_;

    // Internal data structures
    mutable std::mutex mutex_;
    TelemetryData data_;
    std::atomic<bool> stop_requested_{false};
    bool thread_active_{false};
    bool startup_done_{false};
    bool startup_ok_{false};
    BackendStatus status_ = BackendStatus::Running;
    std::chrono::steady_clock::time_point restart_deadline_{};
    std::thread worker_thread_;
    int pipe_fds_[2];  // [0] read, [1] write - used for child process output
    pid_t backend_process_{0};  // PID of the backend process

    // Pipe and process lifecycle helpers
    bool create_pipe();
    void close_pipe_read();
    void close_pipe_write();
    void close_pipe();
    void reset_telemetry();
    void terminate_backend();
    void reap_backend();
    bool is_stop_requested() const;

    // Start the Python backend process
    bool launch_backend();

    // Read and parse telemetry from the process output
    bool read_loop();
    void worker_loop();

    // Parse a single JSON telemetry block from output buffer
    bool parse_telemetry(const std::string& json_str);
};