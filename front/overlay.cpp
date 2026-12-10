#include "overlay.h"

#include <backend.h>
#include <metrics.h>
#include <x11_overlay.h>

#include <png.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csetjmp>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

// Returns false (and logs) from the enclosing function when a Vulkan call fails.
#define VK_TRY(call, what)                                                         \
    do {                                                                           \
        VkResult vk_result_ = (call);                                              \
        if (vk_result_ != VK_SUCCESS) {                                            \
            std::cerr << "Vulkan error: " << (what) << " (VkResult "               \
                      << static_cast<int>(vk_result_) << ")" << std::endl;         \
            return false;                                                          \
        }                                                                          \
    } while (0)

// Places the overlay in the configured screen corner of the primary monitor, with a small
// margin. The window size changes after startup (it fits its content), so right/bottom
// anchored positions have to be recomputed whenever the size changes.
constexpr int kScreenMargin = 10;

void place_window(GLFWwindow* window, OverlayPosition position, int width, int height) {
    int mon_x = 0, mon_y = 0;
    int screen_w = 0, screen_h = 0;
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor()) {
        glfwGetMonitorPos(monitor, &mon_x, &mon_y);
        if (const GLFWvidmode* mode = glfwGetVideoMode(monitor)) {
            screen_w = mode->width;
            screen_h = mode->height;
        }
    }
    const bool right  = position == OverlayPosition::TopRight || position == OverlayPosition::BottomRight;
    const bool bottom = position == OverlayPosition::BottomLeft || position == OverlayPosition::BottomRight;
    // Unknown screen size: fall back to the top-left corner
    int x = mon_x + kScreenMargin;
    int y = mon_y + kScreenMargin;
    if (screen_w > 0 && screen_h > 0) {
        if (right)  x = mon_x + screen_w - width  - kScreenMargin;
        if (bottom) y = mon_y + screen_h - height - kScreenMargin;
    }
    glfwSetWindowPos(window, x, y);
}

// Used by the Dear ImGui Vulkan backend to report errors from its own Vulkan calls.
void imgui_check_vk_result(VkResult err) {
    if (err == VK_SUCCESS) return;
    std::cerr << "Vulkan error (imgui backend): VkResult " << static_cast<int>(err) << std::endl;
    if (err < 0) std::abort();
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_messenger_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT /*types*/,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void* /*user*/) {
    const char* level = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "error" : "warning";
    std::cerr << "[vulkan validation " << level << "] " << data->pMessage << std::endl;
    return VK_FALSE;
}

// Validation layers are opt-in: GAMESTAT_VULKAN_VALIDATION=1
bool validation_requested() {
    const char* v = std::getenv("GAMESTAT_VULKAN_VALIDATION");
    return v && *v && std::strcmp(v, "0") != 0;
}

bool has_instance_layer(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    std::vector<VkLayerProperties> layers(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (const auto& l : layers)
        if (std::strcmp(l.layerName, name) == 0) return true;
    return false;
}

bool has_instance_extension(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> exts(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, exts.data());
    for (const auto& e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

std::string project_root_path() {
    const char* env = std::getenv("GAMESTAT_ROOT");
    if (env && *env) return env;

    char buf[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return ".";
    std::string path(buf, static_cast<size_t>(n));
    for (int i = 0; i < 3; ++i) {
        const size_t pos = path.find_last_of('/');
        if (pos == std::string::npos) return ".";
        path.erase(pos);
    }
    return path;
}

bool load_png_rgba(const std::string& path, std::vector<unsigned char>& out_pixels, int& out_w, int& out_h) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) return false;

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        std::fclose(fp);
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        std::fclose(fp);
        return false;
    }

    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(fp);
        return false;
    }

    png_init_io(png, fp);
    png_read_info(png, info);

    out_w = static_cast<int>(png_get_image_width(png, info));
    out_h = static_cast<int>(png_get_image_height(png, info));
    png_byte color_type = png_get_color_type(png, info);
    png_byte bit_depth = png_get_bit_depth(png, info);

    if (bit_depth == 16) png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);

    png_read_update_info(png, info);

    const size_t row_bytes = png_get_rowbytes(png, info);
    out_pixels.assign(row_bytes * static_cast<size_t>(out_h), 0);
    std::vector<png_bytep> rows(static_cast<size_t>(out_h));
    for (int y = 0; y < out_h; ++y) {
        rows[static_cast<size_t>(y)] = out_pixels.data() + static_cast<size_t>(y) * row_bytes;
    }
    png_read_image(png, rows.data());
    png_read_end(png, nullptr);

    png_destroy_read_struct(&png, &info, nullptr);
    std::fclose(fp);
    return (out_w > 0 && out_h > 0);
}

}  // namespace

Overlay::Overlay() : window_(nullptr), width_(800), height_(600) {}

Overlay::~Overlay() {
    cleanup();
}

bool Overlay::init(int width, int height, const char* title) {
    width_ = width;
    height_ = height;

    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW" << std::endl;
        return false;
    }

    if (!glfwVulkanSupported()) {
        std::cerr << "GLFW: Vulkan is not supported on this system (no loader or ICD found)" << std::endl;
        glfwTerminate();
        return false;
    }

    // Vulkan renders through its own swapchain: GLFW must not create an OpenGL context.
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);                 // shown below, after X11 setup
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);  // used when the platform can composite alpha
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
#ifdef GLFW_MOUSE_PASSTHROUGH
    glfwWindowHint(GLFW_MOUSE_PASSTHROUGH, GLFW_TRUE);        // never steal clicks from the game
#endif
    glfwWindowHint(GLFW_CURSOR, GLFW_CURSOR_DISABLED);

    window_ = glfwCreateWindow(width, height, title, nullptr, nullptr);
    if (!window_) {
        std::cerr << "Failed to create GLFW window" << std::endl;
        glfwTerminate();
        return false;
    }

    // On X11, take the window away from the window manager (override-redirect) so it is
    // not subject to KWin's layering, where an active fullscreen window beats Always-on-Top.
    // Must happen while the window is still hidden. No-op on other platforms.
    x11_overlay::prepare(window_);

    glfwSetWindowPos(window_, 10, 10);  // small margin from the top-left corner, like MangoHud
    glfwShowWindow(window_);
    glfwSetInputMode(window_, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);

    if (!create_instance() || !create_surface() || !pick_physical_device() || !create_device() ||
        !create_swapchain() || !create_render_pass() || !create_framebuffers() ||
        !create_commands_and_sync()) {
        std::cerr << "Failed to initialize Vulkan" << std::endl;
        cleanup();
        return false;
    }

    std::cerr << "Vulkan swapchain: "
              << (transparent_ ? "premultiplied alpha (transparent overlay)" : "opaque (compositing not available)")
              << std::endl;

    IMGUI_CHECKVERSION();
    io_ctx_ = ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;  // an overlay should not write imgui.ini

    ImGui_ImplGlfw_InitForVulkan(window_, true);
    imgui_glfw_initialized_ = true;

    // Initialize ImGui Vulkan backend
    ImGui_ImplVulkan_InitInfo init_info = {};
    init_info.ApiVersion = VK_API_VERSION_1_0;
    init_info.Instance = vk_instance_;
    init_info.PhysicalDevice = physical_device_;
    init_info.Device = device_;
    init_info.QueueFamily = queue_family_;
    init_info.Queue = queue_;
    init_info.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE + 1;
    init_info.MinImageCount = min_image_count_;
    init_info.ImageCount = static_cast<uint32_t>(swapchain_images_.size());
    init_info.PipelineInfoMain.RenderPass = render_pass_;
    init_info.PipelineInfoMain.Subpass = 0;
    init_info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init_info.CheckVkResultFn = imgui_check_vk_result;
    if (!ImGui_ImplVulkan_Init(&init_info)) {
        std::cerr << "Failed to initialize ImGui Vulkan backend" << std::endl;
        cleanup();
        return false;
    }
    imgui_vulkan_initialized_ = true;

    setup_imgui_style();
    metrics_.init();
    load_logo_texture();
    fps_history_.assign(kFpsHistoryCount, -1.0f);
    last_fps_sample_time_ = 0.0;

    return true;
}

void Overlay::cleanup() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
    }

    destroy_logo_texture();

    if (imgui_vulkan_initialized_) {
        ImGui_ImplVulkan_Shutdown();
        imgui_vulkan_initialized_ = false;
    }
    if (imgui_glfw_initialized_) {
        ImGui_ImplGlfw_Shutdown();
        imgui_glfw_initialized_ = false;
    }
    if (io_ctx_) {
        ImGui::DestroyContext(io_ctx_);
        io_ctx_ = nullptr;
    }

    if (device_ != VK_NULL_HANDLE) {
        for (auto& frame : frames_) {
            if (frame.in_flight) vkDestroyFence(device_, frame.in_flight, nullptr);
            if (frame.image_available) vkDestroySemaphore(device_, frame.image_available, nullptr);
            frame = FrameData{};
        }
        if (command_pool_) {  // also frees the command buffers allocated from it
            vkDestroyCommandPool(device_, command_pool_, nullptr);
            command_pool_ = VK_NULL_HANDLE;
        }
        destroy_swapchain_resources(false);
        if (render_pass_) {
            vkDestroyRenderPass(device_, render_pass_, nullptr);
            render_pass_ = VK_NULL_HANDLE;
        }
        vkDestroyDevice(device_, nullptr);
        device_ = VK_NULL_HANDLE;
        queue_ = VK_NULL_HANDLE;
    }

    if (vk_instance_ != VK_NULL_HANDLE) {
        if (surface_) {
            vkDestroySurfaceKHR(vk_instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (debug_messenger_) {
            auto destroy_fn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(vk_instance_, "vkDestroyDebugUtilsMessengerEXT"));
            if (destroy_fn) destroy_fn(vk_instance_, debug_messenger_, nullptr);
            debug_messenger_ = VK_NULL_HANDLE;
        }
        vkDestroyInstance(vk_instance_, nullptr);
        vk_instance_ = VK_NULL_HANDLE;
    }
    physical_device_ = VK_NULL_HANDLE;

    if (window_) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }

    glfwTerminate();
}

// ---------------------------------------------------------------------------
// Vulkan setup
// ---------------------------------------------------------------------------

bool Overlay::create_instance() {
    uint32_t glfw_ext_count = 0;
    const char** glfw_exts = glfwGetRequiredInstanceExtensions(&glfw_ext_count);
    if (!glfw_exts) {
        std::cerr << "GLFW could not determine the required Vulkan instance extensions" << std::endl;
        return false;
    }
    std::vector<const char*> extensions(glfw_exts, glfw_exts + glfw_ext_count);
    std::vector<const char*> layers;

    bool use_debug_utils = false;
    if (validation_requested()) {
        if (has_instance_layer("VK_LAYER_KHRONOS_validation") &&
            has_instance_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
            layers.push_back("VK_LAYER_KHRONOS_validation");
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            use_debug_utils = true;
        } else {
            std::cerr << "Vulkan validation requested but VK_LAYER_KHRONOS_validation is not available"
                      << std::endl;
        }
    }

    VkApplicationInfo app_info = {};
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "GameStat Overlay";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName = "GameStat";
    app_info.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.apiVersion = VK_API_VERSION_1_0;

    VkInstanceCreateInfo create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &app_info;
    create_info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    create_info.ppEnabledExtensionNames = extensions.data();
    create_info.enabledLayerCount = static_cast<uint32_t>(layers.size());
    create_info.ppEnabledLayerNames = layers.data();

    VK_TRY(vkCreateInstance(&create_info, nullptr, &vk_instance_), "vkCreateInstance");

    if (use_debug_utils) {
        auto create_fn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(vk_instance_, "vkCreateDebugUtilsMessengerEXT"));
        if (create_fn) {
            VkDebugUtilsMessengerCreateInfoEXT dbg = {};
            dbg.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                              VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            dbg.pfnUserCallback = debug_messenger_callback;
            create_fn(vk_instance_, &dbg, nullptr, &debug_messenger_);
        }
    }
    return true;
}

bool Overlay::create_surface() {
    VK_TRY(glfwCreateWindowSurface(vk_instance_, window_, nullptr, &surface_),
           "glfwCreateWindowSurface");
    return true;
}

bool Overlay::pick_physical_device() {
    uint32_t count = 0;
    VK_TRY(vkEnumeratePhysicalDevices(vk_instance_, &count, nullptr), "vkEnumeratePhysicalDevices");
    if (count == 0) {
        std::cerr << "No Vulkan physical devices found" << std::endl;
        return false;
    }
    std::vector<VkPhysicalDevice> devices(count);
    VK_TRY(vkEnumeratePhysicalDevices(vk_instance_, &count, devices.data()), "vkEnumeratePhysicalDevices");

    int best_score = -1;
    for (VkPhysicalDevice dev : devices) {
        // Needs VK_KHR_swapchain
        uint32_t ext_count = 0;
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &ext_count, nullptr);
        std::vector<VkExtensionProperties> exts(ext_count);
        vkEnumerateDeviceExtensionProperties(dev, nullptr, &ext_count, exts.data());
        bool has_swapchain = false;
        for (const auto& e : exts)
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) has_swapchain = true;
        if (!has_swapchain) continue;

        // Needs a queue family that supports both graphics and presenting to our surface
        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &qf_count, qfs.data());
        int family = -1;
        for (uint32_t i = 0; i < qf_count; ++i) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present);
            if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
                family = static_cast<int>(i);
                break;
            }
        }
        if (family < 0) continue;

        // Needs at least one surface format and present mode
        uint32_t fmt_count = 0, mode_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface_, &fmt_count, nullptr);
        vkGetPhysicalDeviceSurfacePresentModesKHR(dev, surface_, &mode_count, nullptr);
        if (fmt_count == 0 || mode_count == 0) continue;

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(dev, &props);
        int score = 1;
        switch (props.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: score = 4; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: score = 3; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: score = 2; break;
            default: break;
        }
        if (score > best_score) {
            best_score = score;
            physical_device_ = dev;
            queue_family_ = static_cast<uint32_t>(family);
        }
    }

    if (physical_device_ == VK_NULL_HANDLE) {
        std::cerr << "No Vulkan device supports swapchain presentation to this window" << std::endl;
        return false;
    }

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical_device_, &props);
    std::cerr << "Vulkan device: " << props.deviceName << std::endl;
    return true;
}

bool Overlay::create_device() {
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex = queue_family_;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;

    const char* device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkDeviceCreateInfo create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    create_info.queueCreateInfoCount = 1;
    create_info.pQueueCreateInfos = &queue_info;
    create_info.enabledExtensionCount = 1;
    create_info.ppEnabledExtensionNames = device_extensions;

    VK_TRY(vkCreateDevice(physical_device_, &create_info, nullptr, &device_), "vkCreateDevice");
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    return true;
}

bool Overlay::create_swapchain() {
    VkSurfaceCapabilitiesKHR caps;
    VK_TRY(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device_, surface_, &caps),
           "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");

    // Extent: use what the surface dictates, or the framebuffer size if it leaves it to us
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        int w = 0, h = 0;
        glfwGetFramebufferSize(window_, &w, &h);
        extent.width = std::clamp(static_cast<uint32_t>(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(static_cast<uint32_t>(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent.width == 0 || extent.height == 0) {
        return false;  // minimized: nothing to render to
    }

    // Format: prefer a UNORM format so ImGui colors are not gamma-converted a second time
    uint32_t fmt_count = 0;
    VK_TRY(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_count, nullptr),
           "vkGetPhysicalDeviceSurfaceFormatsKHR");
    std::vector<VkSurfaceFormatKHR> formats(fmt_count);
    VK_TRY(vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device_, surface_, &fmt_count, formats.data()),
           "vkGetPhysicalDeviceSurfaceFormatsKHR");
    VkSurfaceFormatKHR chosen = formats[0];
    const VkFormat preferred[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    bool found = false;
    for (VkFormat want : preferred) {
        for (const auto& f : formats) {
            if (f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                chosen = f;
                found = true;
                break;
            }
        }
        if (found) break;
    }
    if (chosen.format == VK_FORMAT_UNDEFINED) {
        std::cerr << "Surface reports no usable format" << std::endl;
        return false;
    }
    if (render_pass_ != VK_NULL_HANDLE && chosen.format != swapchain_format_) {
        std::cerr << "Surface format changed after the render pass was created" << std::endl;
        return false;
    }
    swapchain_format_ = chosen.format;
    swapchain_color_space_ = chosen.colorSpace;

    // Present mode: FIFO (vsync) is the only mode guaranteed by the spec
    const VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;

    // Image count: one more than the minimum to avoid waiting on the driver
    min_image_count_ = std::max(caps.minImageCount, 2u);
    uint32_t image_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0) image_count = std::min(image_count, caps.maxImageCount);
    image_count = std::max(image_count, min_image_count_);

    // Prefer a premultiplied-alpha swapchain so the overlay background can be see-through
    // (ImGui blending onto a transparent clear yields premultiplied output). Fall back to opaque.
    VkCompositeAlphaFlagBitsKHR composite_alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) {
        composite_alpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    } else if (!(caps.supportedCompositeAlpha & composite_alpha)) {
        const VkCompositeAlphaFlagBitsKHR candidates[] = {
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR};
        for (auto c : candidates) {
            if (caps.supportedCompositeAlpha & c) {
                composite_alpha = c;
                break;
            }
        }
    }
    transparent_ = (composite_alpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);

    VkSwapchainCreateInfoKHR create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    create_info.surface = surface_;
    create_info.minImageCount = image_count;
    create_info.imageFormat = chosen.format;
    create_info.imageColorSpace = chosen.colorSpace;
    create_info.imageExtent = extent;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;  // graphics and present share one family
    create_info.preTransform = caps.currentTransform;
    create_info.compositeAlpha = composite_alpha;
    create_info.presentMode = present_mode;
    create_info.clipped = VK_TRUE;
    create_info.oldSwapchain = swapchain_;

    VkSwapchainKHR new_swapchain = VK_NULL_HANDLE;
    VK_TRY(vkCreateSwapchainKHR(device_, &create_info, nullptr, &new_swapchain), "vkCreateSwapchainKHR");
    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    }
    swapchain_ = new_swapchain;
    swapchain_extent_ = extent;

    uint32_t actual_count = 0;
    VK_TRY(vkGetSwapchainImagesKHR(device_, swapchain_, &actual_count, nullptr), "vkGetSwapchainImagesKHR");
    swapchain_images_.resize(actual_count);
    VK_TRY(vkGetSwapchainImagesKHR(device_, swapchain_, &actual_count, swapchain_images_.data()),
           "vkGetSwapchainImagesKHR");

    swapchain_image_views_.assign(actual_count, VK_NULL_HANDLE);
    render_finished_.assign(actual_count, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < actual_count; ++i) {
        VkImageViewCreateInfo view_info = {};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = swapchain_images_[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = swapchain_format_;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_TRY(vkCreateImageView(device_, &view_info, nullptr, &swapchain_image_views_[i]),
               "vkCreateImageView");

        // One "render finished" semaphore per swapchain image: presentation of image i
        // is the only thing that waits on semaphore i.
        VkSemaphoreCreateInfo sem_info = {};
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_TRY(vkCreateSemaphore(device_, &sem_info, nullptr, &render_finished_[i]), "vkCreateSemaphore");
    }
    return true;
}

bool Overlay::create_render_pass() {
    VkAttachmentDescription color = {};
    color.format = swapchain_format_;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentReference color_ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};

    VkSubpassDescription subpass = {};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    // Wait for the acquire semaphore's stage before writing the color attachment
    VkSubpassDependency dependency = {};
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = 1;
    info.pAttachments = &color;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;

    VK_TRY(vkCreateRenderPass(device_, &info, nullptr, &render_pass_), "vkCreateRenderPass");
    return true;
}

bool Overlay::create_framebuffers() {
    framebuffers_.assign(swapchain_image_views_.size(), VK_NULL_HANDLE);
    for (size_t i = 0; i < swapchain_image_views_.size(); ++i) {
        VkFramebufferCreateInfo info = {};
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        info.renderPass = render_pass_;
        info.attachmentCount = 1;
        info.pAttachments = &swapchain_image_views_[i];
        info.width = swapchain_extent_.width;
        info.height = swapchain_extent_.height;
        info.layers = 1;
        VK_TRY(vkCreateFramebuffer(device_, &info, nullptr, &framebuffers_[i]), "vkCreateFramebuffer");
    }
    return true;
}

bool Overlay::create_commands_and_sync() {
    VkCommandPoolCreateInfo pool_info = {};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = queue_family_;
    VK_TRY(vkCreateCommandPool(device_, &pool_info, nullptr, &command_pool_), "vkCreateCommandPool");

    VkCommandBuffer buffers[kFramesInFlight];
    VkCommandBufferAllocateInfo alloc_info = {};
    alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.commandPool = command_pool_;
    alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandBufferCount = kFramesInFlight;
    VK_TRY(vkAllocateCommandBuffers(device_, &alloc_info, buffers), "vkAllocateCommandBuffers");

    for (uint32_t i = 0; i < kFramesInFlight; ++i) {
        frames_[i].command_buffer = buffers[i];

        VkSemaphoreCreateInfo sem_info = {};
        sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_TRY(vkCreateSemaphore(device_, &sem_info, nullptr, &frames_[i].image_available), "vkCreateSemaphore");

        // Start signaled so the very first vkWaitForFences returns immediately
        VkFenceCreateInfo fence_info = {};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK_TRY(vkCreateFence(device_, &fence_info, nullptr, &frames_[i].in_flight), "vkCreateFence");
    }
    return true;
}

void Overlay::destroy_swapchain_resources(bool keep_swapchain_handle) {
    for (VkFramebuffer fb : framebuffers_)
        if (fb) vkDestroyFramebuffer(device_, fb, nullptr);
    framebuffers_.clear();
    for (VkImageView view : swapchain_image_views_)
        if (view) vkDestroyImageView(device_, view, nullptr);
    swapchain_image_views_.clear();
    for (VkSemaphore sem : render_finished_)
        if (sem) vkDestroySemaphore(device_, sem, nullptr);
    render_finished_.clear();
    swapchain_images_.clear();

    if (!keep_swapchain_handle && swapchain_) {
        vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool Overlay::recreate_swapchain() {
    vkDeviceWaitIdle(device_);
    destroy_swapchain_resources(true);  // the old handle is handed to vkCreateSwapchainKHR
    if (!create_swapchain() || !create_framebuffers()) {
        return false;
    }
    ImGui_ImplVulkan_SetMinImageCount(min_image_count_);
    return true;
}

static uint32_t find_memory_type(VkPhysicalDevice physical_device, uint32_t type_filter, VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties mem_props;
    vkGetPhysicalDeviceMemoryProperties(physical_device, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool Overlay::load_logo_texture() {
    const std::string path = project_root_path() + "/gamestat.png";
    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;
    if (!load_png_rgba(path, pixels, width, height)) {
        std::cerr << "GameStat: could not load logo: " << path << std::endl;
        return false;
    }

    const VkDeviceSize image_size = static_cast<VkDeviceSize>(width) * static_cast<VkDeviceSize>(height) * 4;

    VkBuffer staging_buffer = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;

    VkBufferCreateInfo buffer_info = {};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = image_size;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &buffer_info, nullptr, &staging_buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device_, staging_buffer, &req);
    VkMemoryAllocateInfo alloc_info = {};
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.allocationSize = req.size;
    alloc_info.memoryTypeIndex = find_memory_type(physical_device_, req.memoryTypeBits,
                                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (alloc_info.memoryTypeIndex == UINT32_MAX) {
        vkDestroyBuffer(device_, staging_buffer, nullptr);
        return false;
    }
    if (vkAllocateMemory(device_, &alloc_info, nullptr, &staging_memory) != VK_SUCCESS) {
        vkDestroyBuffer(device_, staging_buffer, nullptr);
        return false;
    }
    vkBindBufferMemory(device_, staging_buffer, staging_memory, 0);

    void* mapped = nullptr;
    vkMapMemory(device_, staging_memory, 0, image_size, 0, &mapped);
    std::memcpy(mapped, pixels.data(), static_cast<size_t>(image_size));
    vkUnmapMemory(device_, staging_memory);

    VkImageCreateInfo image_info = {};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent.width = static_cast<uint32_t>(width);
    image_info.extent.height = static_cast<uint32_t>(height);
    image_info.extent.depth = 1;
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &image_info, nullptr, &logo_image_) != VK_SUCCESS) {
        vkDestroyBuffer(device_, staging_buffer, nullptr);
        vkFreeMemory(device_, staging_memory, nullptr);
        return false;
    }

    vkGetImageMemoryRequirements(device_, logo_image_, &req);
    alloc_info.allocationSize = req.size;
    alloc_info.memoryTypeIndex = find_memory_type(physical_device_, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc_info.memoryTypeIndex == UINT32_MAX ||
        vkAllocateMemory(device_, &alloc_info, nullptr, &logo_image_memory_) != VK_SUCCESS) {
        vkDestroyImage(device_, logo_image_, nullptr);
        logo_image_ = VK_NULL_HANDLE;
        vkDestroyBuffer(device_, staging_buffer, nullptr);
        vkFreeMemory(device_, staging_memory, nullptr);
        return false;
    }
    vkBindImageMemory(device_, logo_image_, logo_image_memory_, 0);

    VkCommandBufferAllocateInfo cmd_alloc = {};
    cmd_alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd_alloc.commandPool = command_pool_;
    cmd_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_alloc.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device_, &cmd_alloc, &cmd) != VK_SUCCESS) {
        vkDestroyBuffer(device_, staging_buffer, nullptr);
        vkFreeMemory(device_, staging_memory, nullptr);
        return false;
    }

    VkCommandBufferBeginInfo begin_info = {};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin_info);

    VkImageMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = logo_image_;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &barrier);

    VkBufferImageCopy region = {};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
    vkCmdCopyBufferToImage(cmd, staging_buffer, logo_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &barrier);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue_);

    vkFreeCommandBuffers(device_, command_pool_, 1, &cmd);
    vkDestroyBuffer(device_, staging_buffer, nullptr);
    vkFreeMemory(device_, staging_memory, nullptr);

    VkImageViewCreateInfo view_info = {};
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = logo_image_;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.layerCount = 1;
    if (vkCreateImageView(device_, &view_info, nullptr, &logo_image_view_) != VK_SUCCESS) return false;

    VkSamplerCreateInfo sampler_info = {};
    sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler_info.magFilter = VK_FILTER_LINEAR;
    sampler_info.minFilter = VK_FILTER_LINEAR;
    sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_info.maxLod = 1.0f;
    if (vkCreateSampler(device_, &sampler_info, nullptr, &logo_sampler_) != VK_SUCCESS) return false;

    logo_texture_id_ = ImGui_ImplVulkan_AddTexture(logo_sampler_, logo_image_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    logo_width_ = width;
    logo_height_ = height;
    return logo_texture_id_ != VK_NULL_HANDLE;
}

void Overlay::destroy_logo_texture() {
    if (imgui_vulkan_initialized_ && logo_texture_id_ != VK_NULL_HANDLE) {
        ImGui_ImplVulkan_RemoveTexture(logo_texture_id_);
        logo_texture_id_ = VK_NULL_HANDLE;
    }
    if (device_ == VK_NULL_HANDLE) return;
    if (logo_sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(device_, logo_sampler_, nullptr);
        logo_sampler_ = VK_NULL_HANDLE;
    }
    if (logo_image_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(device_, logo_image_view_, nullptr);
        logo_image_view_ = VK_NULL_HANDLE;
    }
    if (logo_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(device_, logo_image_, nullptr);
        logo_image_ = VK_NULL_HANDLE;
    }
    if (logo_image_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(device_, logo_image_memory_, nullptr);
        logo_image_memory_ = VK_NULL_HANDLE;
    }
    logo_width_ = 0;
    logo_height_ = 0;
}

void Overlay::setup_imgui_style() {
    ImGuiIO& io = ImGui::GetIO();
    ImGuiStyle& style = ImGui::GetStyle();

    // Clean scalable sans font at a small, MangoHud-like size
    io.Fonts->AddFontDefaultVector();
    style.FontSizeBase = 15.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.008f, 0.008f, 0.008f, 0.50f);  // MangoHud: #020202 @ 50%
    colors[ImGuiCol_Text] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_Border] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_Separator] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);    // barely visible divider

    // Flat, compact, square corners
    style.WindowRounding = 0.0f;
    style.WindowBorderSize = 0.0f;
    style.WindowPadding = ImVec2(8, 6);
    style.ItemSpacing = ImVec2(0, 2);
    style.SeparatorTextBorderSize = 1.0f;
}

ImVec2 Overlay::framebuffer_size() const {
    int w, h;
    if (window_) {
        glfwGetFramebufferSize(window_, &w, &h);
        return ImVec2(static_cast<float>(w), static_cast<float>(h));
    }
    return ImVec2(static_cast<float>(width_), static_cast<float>(height_));
}

// ---------------------------------------------------------------------------
// Frame loop
// ---------------------------------------------------------------------------

void Overlay::draw_frame(ImDrawData* draw_data) {
    FrameData& frame = frames_[frame_index_];

    // Wait until the GPU is done with the resources of this frame slot
    if (vkWaitForFences(device_, 1, &frame.in_flight, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        return;
    }

    uint32_t image_index = 0;
    VkResult result = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, frame.image_available,
                                            VK_NULL_HANDLE, &image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        swapchain_rebuild_ = true;  // fence stays signaled, nothing was submitted
        return;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        std::cerr << "Vulkan error: vkAcquireNextImageKHR (VkResult " << static_cast<int>(result) << ")"
                  << std::endl;
        return;
    }
    if (result == VK_SUBOPTIMAL_KHR) swapchain_rebuild_ = true;  // still usable this frame

    vkResetFences(device_, 1, &frame.in_flight);
    vkResetCommandBuffer(frame.command_buffer, 0);

    VkCommandBufferBeginInfo begin_info = {};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(frame.command_buffer, &begin_info);

    // Fully transparent when the swapchain composites alpha, plain black otherwise
    VkClearValue clear_value = {};
    clear_value.color = {{0.0f, 0.0f, 0.0f, transparent_ ? 0.0f : 1.0f}};

    VkRenderPassBeginInfo rp_begin = {};
    rp_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp_begin.renderPass = render_pass_;
    rp_begin.framebuffer = framebuffers_[image_index];
    rp_begin.renderArea.offset = {0, 0};
    rp_begin.renderArea.extent = swapchain_extent_;
    rp_begin.clearValueCount = 1;
    rp_begin.pClearValues = &clear_value;
    vkCmdBeginRenderPass(frame.command_buffer, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);

    ImGui_ImplVulkan_RenderDrawData(draw_data, frame.command_buffer);

    vkCmdEndRenderPass(frame.command_buffer);
    vkEndCommandBuffer(frame.command_buffer);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &frame.image_available;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &frame.command_buffer;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_finished_[image_index];
    if (vkQueueSubmit(queue_, 1, &submit, frame.in_flight) != VK_SUCCESS) {
        // The fence was already reset and will never signal: this frame slot is unusable.
        std::cerr << "Vulkan error: vkQueueSubmit failed, closing overlay" << std::endl;
        glfwSetWindowShouldClose(window_, GLFW_TRUE);
        return;
    }

    VkPresentInfoKHR present = {};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_finished_[image_index];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &image_index;
    result = vkQueuePresentKHR(queue_, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        swapchain_rebuild_ = true;
    } else if (result != VK_SUCCESS) {
        std::cerr << "Vulkan error: vkQueuePresentKHR (VkResult " << static_cast<int>(result) << ")"
                  << std::endl;
    }

    frame_index_ = (frame_index_ + 1) % kFramesInFlight;
}

bool Overlay::run(BackendCommunicator& communicator) {
    if (!window_) {
        std::cerr << "Overlay not initialized" << std::endl;
        return true;
    }

    bool show_demo_window = false;
    bool show_another_window = false;

    double last_time = glfwGetTime();
    int frame_count = 0;
    double overlay_fps = 0.0;
    bool placed = false;   // window moved to its configured corner at least once
    OverlayPosition placed_position = OverlayPosition::TopLeft;   // corner it was last placed in

    while (!glfwWindowShouldClose(window_)) {
        glfwPollEvents();
        x11_overlay::keep_on_top();  // stay above windows (games) mapped after us

        // Nothing can be presented to a zero-sized (minimized) window
        int fb_w = 0, fb_h = 0;
        glfwGetFramebufferSize(window_, &fb_w, &fb_h);
        if (fb_w == 0 || fb_h == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        if (swapchain_rebuild_) {
            if (!recreate_swapchain()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            swapchain_rebuild_ = false;
        }

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        auto telemetry = communicator.get_telemetry();
        double age = communicator.get_age();
        metrics_.update(telemetry, age);
        const BackendStatusSnapshot backend_status = communicator.get_status();

        const double now = glfwGetTime();
        if (now - last_fps_sample_time_ >= kFpsSampleInterval) {
            float sample = -1.0f;
            if (telemetry.fps.available && telemetry.fps.fps.has_value() && telemetry.fps.fps.value() >= 0.0f) {
                sample = telemetry.fps.fps.value();
            }
            fps_history_.push_back(sample);
            if (static_cast<int>(fps_history_.size()) > kFpsHistoryCount) {
                fps_history_.erase(fps_history_.begin());
            }
            last_fps_sample_time_ = now;
        }

        ImVec2 fb_size = framebuffer_size();

        // The ImGui window fills the (small) overlay window; the overlay window is resized
        // to fit the content below.
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(fb_size);

        ImGuiWindowFlags window_flags = ImGuiWindowFlags_NoTitleBar |
                                        ImGuiWindowFlags_NoResize |
                                        ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse |
                                        ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus |
                                        ImGuiWindowFlags_NoNavFocus ;

        ImGui::Begin("GameStat Overlay", nullptr, window_flags);

        ImVec2 content_size = ImVec2(0.0f, 0.0f);
        const float logo_h = (logo_texture_id_ != VK_NULL_HANDLE && logo_height_ > 0) ? 30.0f : 0.0f;
        const float logo_w = (logo_h > 0.0f)
            ? logo_h * (static_cast<float>(logo_width_) / static_cast<float>(logo_height_))
            : 0.0f;
        const float logo_gap = (logo_h > 0.0f) ? 6.0f : 0.0f;
        const ImVec2 content_origin = ImGui::GetCursorScreenPos();

        const bool show_fps_chart = (logo_h > 0.0f) && telemetry.config.fps_history;
        const float chart_gap = show_fps_chart ? 4.0f : 0.0f;
        const float left_col_w = (logo_h > 0.0f) ? logo_w : 0.0f;

        if (logo_h > 0.0f) {
            ImGui::GetWindowDrawList()->AddImage((ImTextureID)(uintptr_t)logo_texture_id_,
                                                 content_origin,
                                                 ImVec2(content_origin.x + logo_w, content_origin.y + logo_h));
            ImGui::SetCursorScreenPos(ImVec2(content_origin.x + left_col_w + logo_gap, content_origin.y));
        }

        const float metrics_offset_x = (logo_h > 0.0f) ? (left_col_w + logo_gap) : 0.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##content_area", ImVec2(0.0f, 0.0f), 0,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

        if (backend_status.status == BackendStatus::PermanentlyFailed) {
            const char* line1 = "BACKEND CRASHED PERMANENTLY";
            const char* line2 = "RESTART LIMIT REACHED";
            const ImVec4 red = ImVec4(0.92f, 0.22f, 0.22f, 1.0f);
            const ImVec2 size1 = ImGui::CalcTextSize(line1);
            const ImVec2 size2 = ImGui::CalcTextSize(line2);
            const float max_w = std::fmax(size1.x, size2.x);
            const float line_spacing = ImGui::GetStyle().ItemSpacing.y + 2.0f;

            ImGui::PushStyleColor(ImGuiCol_Text, red);
            ImGui::SetCursorPosX((max_w - size1.x) * 0.5f);
            ImVec2 pos1 = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(pos1.x + 1.0f, pos1.y));
            ImGui::TextUnformatted(line1);
            ImGui::SetCursorScreenPos(pos1);
            ImGui::TextUnformatted(line1);

            ImGui::Dummy(ImVec2(0.0f, line_spacing));
            ImGui::SetCursorPosX((max_w - size2.x) * 0.5f);
            ImVec2 pos2 = ImGui::GetCursorScreenPos();
            ImGui::SetCursorScreenPos(ImVec2(pos2.x + 1.0f, pos2.y));
            ImGui::TextUnformatted(line2);
            ImGui::SetCursorScreenPos(pos2);
            ImGui::TextUnformatted(line2);
            ImGui::PopStyleColor();

            content_size = ImVec2(max_w, size1.y + line_spacing + size2.y);
        } else {
            metrics_.render();
            content_size = metrics_.content_size();

            if (backend_status.status == BackendStatus::Restarting) {
                const auto now = std::chrono::steady_clock::now();
                long long remaining_ms = 0;
                if (backend_status.restart_deadline > now) {
                    remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        backend_status.restart_deadline - now).count();
                }
                const long long remaining_s = (remaining_ms + 999) / 1000;

                char line[128];
                std::snprintf(line, sizeof(line), "Backend crashed - Restarting...");
                char countdown[64];
                std::snprintf(countdown, sizeof(countdown), "Restarting in %llds", remaining_s);

                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.92f, 0.22f, 0.22f, 1.0f));
                ImGui::TextUnformatted(line);
                ImGui::TextUnformatted(countdown);
                ImGui::PopStyleColor();

                const ImVec2 line_size = ImGui::CalcTextSize(line);
                const ImVec2 countdown_size = ImGui::CalcTextSize(countdown);
                const float status_w = std::fmax(line_size.x, countdown_size.x);
                const float bottom = ImGui::GetItemRectMax().y - ImGui::GetWindowPos().y - ImGui::GetStyle().WindowPadding.y;
                content_size.x = std::fmax(content_size.x, status_w);
                content_size.y = bottom;
            }
        }

        ImGui::EndChild();
        ImGui::PopStyleVar();

        if (show_fps_chart) {
            const float chart_x = content_origin.x;
            const float chart_y = content_origin.y + logo_h + chart_gap;
            float chart_h = content_size.y - (logo_h + chart_gap);
            if (chart_h < 20.0f) chart_h = 20.0f;
            if (left_col_w > 0.0f) {
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(ImVec2(chart_x, chart_y),
                                  ImVec2(chart_x + left_col_w, chart_y + chart_h),
                                  IM_COL32(255, 255, 255, 8));

                float ref_fps = 0.0f;
                if (telemetry.fps.average_fps.has_value() && telemetry.fps.average_fps.value() > 0.0f) {
                    ref_fps = telemetry.fps.average_fps.value();
                } else {
                    for (float v : fps_history_) {
                        if (v > ref_fps) ref_fps = v;
                    }
                }
                if (ref_fps < 1.0f) ref_fps = 1.0f;

                const int count = static_cast<int>(fps_history_.size());
                const float row_h = chart_h / static_cast<float>(kFpsHistoryCount);
                for (int i = 0; i < count; ++i) {
                    const int idx = count - 1 - i; // newest at top
                    const float v = fps_history_[static_cast<size_t>(idx)];
                    if (v < 0.0f) continue;

                    const float ratio = std::clamp(v / ref_fps, 0.0f, 1.0f);
                    const float bar_w = std::fmax(1.0f, std::floor(ratio * left_col_w));
                    const float y0 = chart_y + static_cast<float>(i) * row_h;
                    const float y1 = y0 + std::fmax(1.0f, std::floor(row_h - 1.0f));

                    ImU32 color = IM_COL32(210, 70, 70, 210);
                    if (ratio >= 0.85f) {
                        color = IM_COL32(80, 200, 120, 210);
                    } else if (ratio >= 0.60f) {
                        color = IM_COL32(230, 190, 60, 210);
                    }

                    dl->AddRectFilled(ImVec2(chart_x, y0), ImVec2(chart_x + bar_w, y1), color);
                }
            }
            content_size.y = std::fmax(content_size.y, logo_h + chart_gap + chart_h);
        }

        if (logo_h > 0.0f) {
            content_size.x = metrics_offset_x + content_size.x;
            content_size.y = std::fmax(content_size.y, logo_h);
        }

        const ImVec2 pad = ImGui::GetStyle().WindowPadding;
        ImGui::End();

        // Fit the OS window to the content (applies from the next frame)
        const int want_w = static_cast<int>(std::ceil(content_size.x + pad.x * 2.0f));
        const int want_h = static_cast<int>(std::ceil(content_size.y + pad.y * 2.0f));
        int cur_w = 0, cur_h = 0;
        glfwGetWindowSize(window_, &cur_w, &cur_h);
        const OverlayPosition want_pos = metrics_.position();
        if (want_w > 0 && want_h > 0 &&
            (!placed || cur_w != want_w || cur_h != want_h || want_pos != placed_position)) {
            glfwSetWindowSize(window_, want_w, want_h);
            place_window(window_, want_pos, want_w, want_h);
            placed = true;
            placed_position = want_pos;
        }

        // Render ImGui drawing commands, then submit and present the frame
        ImGui::Render();
        draw_frame(ImGui::GetDrawData());
    }

    vkDeviceWaitIdle(device_);
    return true;
}
