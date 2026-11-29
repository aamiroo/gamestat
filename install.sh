#!/usr/bin/env bash

set -Eeuo pipefail

# Project root
PROJECT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"

# Terminal colors
RESET=$'\033[0m'
BOLD=$'\033[1m'
DIM=$'\033[2m'

GREEN=$'\033[38;5;78m'
WHITE=$'\033[38;5;255m'
GRAY=$'\033[38;5;245m'
RED=$'\033[38;5;203m'
YELLOW=$'\033[38;5;221m'

# Installation progress
TOTAL_STEPS=13
CURRENT_STEP=0
STEP_DESC=""
STEP_WARNINGS=()
STEP_REPORTED=0
CAPTURED_OUTPUT=""

start_step() {
    ((++CURRENT_STEP))

    STEP_DESC="$1"
    STEP_WARNINGS=()
    STEP_REPORTED=0
}

step_line() {
    local status="$1" color="$2" joined
    printf "  ${color}${BOLD}[%02d/%02d]${RESET} %-42s ${color}%s${RESET}" \
        "$CURRENT_STEP" "$TOTAL_STEPS" "$STEP_DESC" "$status"
    if ((${#STEP_WARNINGS[@]})); then
        printf -v joined '%s; ' "${STEP_WARNINGS[@]}"
        printf " ${YELLOW}[WARN: %s]${RESET}" "${joined%; }"
    fi
    printf '\n'
}

finish_step() {
    local status="${1:-OK}"
    ((STEP_REPORTED)) && return 0
    STEP_REPORTED=1
    case "$status" in
        OK) step_line "OK" "$GREEN" ;;
        SKIP) step_line "SKIP" "$YELLOW" ;;
        FAILED) step_line "FAILED" "$RED" ;;
    esac
}

fail_step() {
    ((STEP_REPORTED)) && return 0
    finish_step FAILED
}

# UI
print_header() {
    if [[ -t 1 ]]; then
        clear
    fi

    printf '\n'
    printf "  ${GREEN}${BOLD}GAMESTAT${RESET} ${GRAY}/ SYSTEM TOOLS${RESET}\n"
    printf "  ${GRAY}HARDWARE TELEMETRY & PERFORMANCE MONITOR${RESET}\n"
    printf '\n'
    printf "  ${GRAY}------------------------------------------------${RESET}\n"
    printf '\n'
}

print_section() {
    printf '\n'
    printf "  ${GREEN}${BOLD}%s${RESET}\n" "$1"
    printf "  ${GRAY}------------------------------------------------${RESET}\n"
}

print_info() { :; }

print_success() { :; }

print_warning() {
    STEP_WARNINGS+=("$1")
}

print_error() {
    printf "  ${RED}[FAIL]${RESET} %s\n" "$1" >&2
}

print_step() {
    printf '\n'
    printf "  ${GREEN}${BOLD}[%s]${RESET} %s\n" "$1" "$2"
}

# Helpers
on_error() {
    local code=$?
    fail_step
    print_error "Installation aborted at line $1 (exit $code)"
    exit "$code"
}

die() {
    fail_step
    print_error "$1"
    exit 1
}

report_failed_command() {
    print_error "Command failed: $1"
    if [[ -n "$2" ]]; then
        printf '%s\n' "$2" >&2
    fi
}

run_quiet() {
    local quoted arg display="" status=0
    for arg in "$@"; do
        printf -v quoted '%q' "$arg"
        display+="${display:+ }$quoted"
    done
    if CAPTURED_OUTPUT="$("$@" 2>&1)"; then
        return 0
    else
        status=$?
        report_failed_command "$display" "$CAPTURED_OUTPUT"
        return "$status"
    fi
}

run_quiet_script() {
    local script="$1" status=0
    if CAPTURED_OUTPUT="$(bash -o pipefail -c "$script" 2>&1)"; then
        return 0
    else
        status=$?
        report_failed_command "$script" "$CAPTURED_OUTPUT"
        return "$status"
    fi
}

have_cmd() {
    command -v "$1" >/dev/null 2>&1
}

reset_stale_cache() {
    local build_dir="$1" source_dir="$2"
    if [[ -f "$build_dir/CMakeCache.txt" ]] && \
       ! grep -Fxq "CMAKE_HOME_DIRECTORY:INTERNAL=$source_dir" "$build_dir/CMakeCache.txt"; then
        print_warning "stale CMake cache; regenerating"
        rm -f -- "$build_dir/CMakeCache.txt"
        rm -rf -- "$build_dir/CMakeFiles"
    fi
}

python_at_least_313() {
    local version
    version="$("$1" -c 'import sys; print("%d.%d" % sys.version_info[:2])' 2>/dev/null)" || return 1
    [[ "$version" == 3.* ]] || [[ "$version" == [4-9].* ]] || [[ "$version" == [1-9][0-9].* ]] || return 1
    local major="${version%%.*}"
    local minor="${version#*.}"
    ((major > 3 || minor >= 13))
}

install_packages() {
    (($#)) || return 0
    if ((CAN_INSTALL == 0)); then
        print_error "Root privileges or non-interactive sudo are required to install: $*"
        return 1
    fi

    case "$PKG_MANAGER" in
        apt)
            run_quiet "${SUDO[@]}" apt-get update -qq || return $?
            run_quiet "${SUDO[@]}" apt-get install -y --no-install-recommends "$@" || return $?
            ;;
        dnf)
            run_quiet "${SUDO[@]}" dnf install -y "$@" || return $?
            ;;
        zypper)
            run_quiet "${SUDO[@]}" zypper --non-interactive install "$@" || return $?
            ;;
        pacman)
            run_quiet "${SUDO[@]}" pacman -S --noconfirm --needed "$@" || return $?
            ;;
        apk)
            run_quiet "${SUDO[@]}" apk add --no-cache "$@" || return $?
            ;;
        *)
            print_error "Unsupported package manager; install manually: $*"
            return 1
            ;;
    esac
}

trap 'on_error $LINENO' ERR

# Start installer
print_header

print_section "INSTALLATION INITIALIZATION"

print_info "Project: $PROJECT_ROOT"
print_info "Platform: Linux"
print_success "Installer initialized"

start_step "Detecting system and environment"
[[ "$(uname -s)" == "Linux" ]] || die "GameStat installer supports Linux only"
[[ -d "$PROJECT_ROOT/back" && -d "$PROJECT_ROOT/front" && \
   -d "$PROJECT_ROOT/frame-capture" && -d "$PROJECT_ROOT/imgui" ]] || \
    die "Project layout incomplete under $PROJECT_ROOT"
[[ -w "$PROJECT_ROOT" ]] || die "Project directory is not writable: $PROJECT_ROOT"
print_info "Kernel: $(uname -s) $(uname -r) ($(uname -m))"
print_info "User: $(id -un) (uid $(id -u))"
print_info "Home: $HOME"
print_success "System and project layout detected"
finish_step OK

start_step "Detecting distribution / package manager"
DISTRO="unknown"
if [[ -r /etc/os-release ]]; then
    # shellcheck source=/dev/null
    . /etc/os-release
    DISTRO="${PRETTY_NAME:-${NAME:-unknown}}"
fi
PKG_MANAGER="unknown"
if have_cmd apt-get; then
    PKG_MANAGER=apt
elif have_cmd dnf; then
    PKG_MANAGER=dnf
elif have_cmd zypper; then
    PKG_MANAGER=zypper
elif have_cmd pacman; then
    PKG_MANAGER=pacman
elif have_cmd apk; then
    PKG_MANAGER=apk
fi
print_info "Distribution: $DISTRO"
print_info "Package manager: $PKG_MANAGER"

PKG_CXX=""
PKG_MAKE=""
PKG_CMAKE=""
PKG_PKGCONFIG=""
PKG_GLFW=""
PKG_VULKAN=""
PKG_X11=()
PKG_GL=()
PKG_EGL=()
PKG_VULKAN_TOOLS=""
case "$PKG_MANAGER" in
    apt)
        PKG_CXX=build-essential
        PKG_MAKE=build-essential
        PKG_CMAKE=cmake
        PKG_PKGCONFIG=pkg-config
        PKG_GLFW=libglfw3-dev
        PKG_VULKAN=libvulkan-dev
        PKG_X11=(libx11-dev libxext-dev)
        PKG_GL=(libgl-dev)
        PKG_EGL=(libegl-dev)
        PKG_VULKAN_TOOLS=vulkan-tools
        ;;
    dnf)
        PKG_CXX=gcc-c++
        PKG_MAKE=make
        PKG_CMAKE=cmake
        PKG_PKGCONFIG=pkgconf-pkg-config
        PKG_GLFW=glfw-devel
        PKG_VULKAN=vulkan-devel
        PKG_X11=(libX11-devel libXext-devel)
        PKG_GL=(mesa-libGL-devel)
        PKG_EGL=(mesa-libEGL-devel)
        PKG_VULKAN_TOOLS=vulkan-tools
        ;;
    zypper)
        PKG_CXX=gcc-c++
        PKG_MAKE=make
        PKG_CMAKE=cmake
        PKG_PKGCONFIG=pkg-config
        PKG_GLFW=glfw3-devel
        PKG_VULKAN=vulkan-devel
        PKG_X11=(libX11-devel libXext-devel)
        PKG_GL=(Mesa-libGL-devel)
        PKG_EGL=(Mesa-libEGL-devel)
        PKG_VULKAN_TOOLS=vulkan-tools
        ;;
    pacman)
        PKG_CXX=base-devel
        PKG_MAKE=base-devel
        PKG_CMAKE=cmake
        PKG_PKGCONFIG=pkgconf
        PKG_GLFW=glfw
        PKG_VULKAN=vulkan-headers
        PKG_X11=(libx11 libxext)
        PKG_GL=(mesa)
        PKG_EGL=(mesa)
        PKG_VULKAN_TOOLS=vulkan-tools
        ;;
    apk)
        PKG_CXX=build-base
        PKG_MAKE=build-base
        PKG_CMAKE=cmake
        PKG_PKGCONFIG=pkgconf
        PKG_GLFW=glfw-dev
        PKG_VULKAN=vulkan-headers
        PKG_X11=(libx11-dev libxext-dev)
        PKG_GL=(mesa-dev)
        PKG_EGL=(mesa-dev)
        PKG_VULKAN_TOOLS=vulkan-tools
        ;;
esac
print_success "Package names selected"
finish_step OK

start_step "Checking permissions and sudo availability"
SUDO=()
CAN_INSTALL=0
if ((EUID == 0)); then
    CAN_INSTALL=1
    print_warning "running as root; sudo off"
elif have_cmd sudo && sudo -n true 2>/dev/null; then
    SUDO=(sudo -n)
    CAN_INSTALL=1
    print_success "Non-interactive sudo available"
else
    print_warning "no non-interactive sudo; manual install needed"
fi
finish_step OK

start_step "Checking system dependencies"
print_info "Required: C++ toolchain, CMake, make, pkg-config, Vulkan dev, GLFW dev"
print_info "Optional: X11/Xext, GLX/EGL dev headers, vulkan-tools"
REQUIRED_PKGS=()
OPTIONAL_PKGS=()
if [[ -n "$PKG_CXX" ]] && ! have_cmd c++; then REQUIRED_PKGS+=("$PKG_CXX"); fi
if [[ -n "$PKG_MAKE" ]] && ! have_cmd make; then REQUIRED_PKGS+=("$PKG_MAKE"); fi
if [[ -n "$PKG_CMAKE" ]] && ! have_cmd cmake; then REQUIRED_PKGS+=("$PKG_CMAKE"); fi
if [[ -n "$PKG_PKGCONFIG" ]] && ! have_cmd pkg-config; then REQUIRED_PKGS+=("$PKG_PKGCONFIG"); fi
if [[ -n "$PKG_GLFW" ]] && ! pkg-config --exists glfw3; then REQUIRED_PKGS+=("$PKG_GLFW"); fi
if [[ -n "$PKG_VULKAN" ]] && ! pkg-config --exists vulkan; then REQUIRED_PKGS+=("$PKG_VULKAN"); fi

if ! pkg-config --exists x11 xext; then
    OPTIONAL_PKGS+=("${PKG_X11[@]}")
    print_warning "X11/Xext dev absent; no fullscreen overlay"
fi
if ! pkg-config --exists gl; then
    OPTIONAL_PKGS+=("${PKG_GL[@]}")
    print_warning "GLX dev absent; interceptor skipped"
fi
if ! pkg-config --exists egl; then
    OPTIONAL_PKGS+=("${PKG_EGL[@]}")
    print_warning "EGL dev absent; interceptor skipped"
fi
if [[ -n "$PKG_VULKAN_TOOLS" ]] && ! have_cmd vulkaninfo; then
    OPTIONAL_PKGS+=("$PKG_VULKAN_TOOLS")
fi

if ((${#REQUIRED_PKGS[@]})); then
    print_info "Installing required packages: ${REQUIRED_PKGS[*]}"
    install_packages "${REQUIRED_PKGS[@]}" || die "Required package installation failed"
else
    print_success "All required system dependencies present"
fi
if ((${#OPTIONAL_PKGS[@]})); then
    if ((CAN_INSTALL)) && [[ "$PKG_MANAGER" != unknown ]]; then
        print_info "Installing optional packages: ${OPTIONAL_PKGS[*]}"
        install_packages "${OPTIONAL_PKGS[@]}" || print_warning "optional package install failed; continuing"
    else
        print_warning "optional pkgs skipped: ${OPTIONAL_PKGS[*]}"
    fi
fi

for tool in c++ make cmake pkg-config; do
    have_cmd "$tool" || die "Required command still missing after installation: $tool"
done
pkg-config --exists glfw3 || die "GLFW development files unavailable"
pkg-config --exists vulkan || die "Vulkan development files unavailable"
print_success "Required build tools and development files verified"
finish_step OK

start_step "Verifying Python 3.13+ availability"
PYTHON_CMD=""
for candidate in python3 python3.13 python3.14; do
    if have_cmd "$candidate" && python_at_least_313 "$candidate"; then
        PYTHON_CMD="$candidate"
        break
    fi
done
if [[ -n "$PYTHON_CMD" ]]; then
    print_success "System Python $("$PYTHON_CMD" --version 2>&1) at $(command -v "$PYTHON_CMD")"
else
    print_warning "system Python 3.13+ absent; using uv Python"
fi
finish_step OK

start_step "Detecting or installing uv"
export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
if ! have_cmd uv; then
    print_info "Installing uv to the user home directory"
    if have_cmd curl; then
        run_quiet_script 'curl -LsSf https://astral.sh/uv/install.sh | sh'
    elif have_cmd wget; then
        run_quiet_script 'wget -qO- https://astral.sh/uv/install.sh | sh'
    else
        die "curl or wget is required to install uv"
    fi
    export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
fi
have_cmd uv || die "uv installation failed"
run_quiet uv --version
if [[ -z "$PYTHON_CMD" ]]; then
    run_quiet uv python install 3.13
    run_quiet uv python find 3.13
fi
finish_step OK

start_step "Installing backend dependencies"
[[ -f "$PROJECT_ROOT/back/pyproject.toml" && -f "$PROJECT_ROOT/back/uv.lock" ]] || \
    die "back/pyproject.toml or back/uv.lock missing"
run_quiet_script "cd $(printf '%q' "$PROJECT_ROOT/back") && uv sync --locked"
VENV_PYTHON="$PROJECT_ROOT/back/.venv/bin/python"
[[ -x "$VENV_PYTHON" ]] || die "Backend virtual environment missing at $VENV_PYTHON"
run_quiet "$VENV_PYTHON" - "$PROJECT_ROOT/frame-capture" <<'PY'
import pathlib
import sys

import gamestat_capture
import psutil  # noqa: F401
import pynvml  # noqa: F401  (provided by nvidia-ml-py)

root = pathlib.Path(sys.argv[1]).resolve()
location = pathlib.Path(gamestat_capture.__file__).resolve()
if root not in location.parents:
    raise SystemExit("gamestat_capture resolved outside project: %s" % location)
PY
print_success "uv environment: $VENV_PYTHON"
print_success "psutil, nvidia-ml-py and local gamestat-frame-capture verified"
finish_step OK

start_step "Configuring and building frontend (Release)"
FRONT_BUILD="$PROJECT_ROOT/front/build"
FRONTEND_BIN="$FRONT_BUILD/game_stat_overlay"
JOBS="$(nproc 2>/dev/null || printf '1')"
reset_stale_cache "$FRONT_BUILD" "$PROJECT_ROOT/front"
run_quiet cmake -S "$PROJECT_ROOT/front" -B "$FRONT_BUILD" -DCMAKE_BUILD_TYPE=Release
run_quiet cmake --build "$FRONT_BUILD" --parallel "$JOBS"
[[ -x "$FRONTEND_BIN" ]] || die "Frontend executable was not built: $FRONTEND_BIN"
if ! pkg-config --exists x11 xext; then
    print_warning "X11/Xext support disabled"
else
    print_success "X11/Xext support available"
fi
print_success "Frontend: $FRONTEND_BIN"
finish_step OK

start_step "Configuring and building frame capture (Release)"
FRAME_DIR="$PROJECT_ROOT/frame-capture"
FRAME_BUILD="$FRAME_DIR/build"
USER_DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}"
if [[ "$USER_DATA_DIR" != /* ]]; then
    print_warning "XDG_DATA_HOME not absolute; using default"
    USER_DATA_DIR="$HOME/.local/share"
fi
USER_DATA_DIR="${USER_DATA_DIR%/}"
VULKAN_LAYER_DIR="$USER_DATA_DIR/vulkan/implicit_layer.d"
# The generated manifest uses ../../../<libdir> relative to its own directory.
# Install under the parent of XDG_DATA_HOME so that path resolves to <prefix>/lib.
INSTALL_PREFIX="$(dirname -- "$USER_DATA_DIR")"
INSTALL_DATADIR="$(basename -- "$USER_DATA_DIR")"
reset_stale_cache "$FRAME_BUILD" "$FRAME_DIR"
run_quiet cmake -S "$FRAME_DIR" -B "$FRAME_BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$INSTALL_PREFIX" \
    -DCMAKE_INSTALL_DATADIR="$INSTALL_DATADIR" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH='$ORIGIN'
FC_CONFIGURE_LOG="$CAPTURED_OUTPUT"
run_quiet cmake --build "$FRAME_BUILD" --parallel "$JOBS"
[[ -f "$FRAME_BUILD/libgamestat_event.so" ]] || die "gamestat_event target was not built"

VULKAN_BUILT=1
if grep -q "Vulkan layer will not be built" <<<"$FC_CONFIGURE_LOG"; then
    VULKAN_BUILT=0
fi
if ((VULKAN_BUILT)) && [[ ! -f "$FRAME_BUILD/libgamestat_vulkan_layer.so" ]]; then
    die "Vulkan layer target was configured but not built"
fi
GLX_BUILT=0
EGL_BUILT=0
if grep -q "GLX development files not found" <<<"$FC_CONFIGURE_LOG"; then
    print_warning "GLX interceptor not built (optional)"
elif [[ -f "$FRAME_BUILD/libgamestat_opengl_intercept.so" ]]; then
    GLX_BUILT=1
    print_success "GLX interceptor built"
else
    print_warning "GLX interceptor not built (optional)"
fi
if grep -q "EGL development files not found" <<<"$FC_CONFIGURE_LOG"; then
    print_warning "EGL interceptor not built (optional)"
elif [[ -f "$FRAME_BUILD/libgamestat_egl_intercept.so" ]]; then
    EGL_BUILT=1
    print_success "EGL interceptor built"
else
    print_warning "EGL interceptor not built (optional)"
fi
if ((VULKAN_BUILT)); then
    print_success "Vulkan layer built: $FRAME_BUILD/libgamestat_vulkan_layer.so"
else
    print_warning "Vulkan layer skipped (dev files absent)"
fi
print_success "Frame capture core: $FRAME_BUILD/libgamestat_event.so"
finish_step OK

start_step "Installing Vulkan layer manifest"
MANIFEST_FILE=""
LIB_ABS=""
if ((VULKAN_BUILT)); then
    run_quiet cmake --install "$FRAME_BUILD"
    MANIFEST_FILE="$VULKAN_LAYER_DIR/VkLayer_GAMestat_frame_capture.json"
    [[ -f "$MANIFEST_FILE" ]] || die "CMake did not install the layer manifest: $MANIFEST_FILE"
    run_quiet "$VENV_PYTHON" -c 'import json, sys; print(json.load(open(sys.argv[1]))["layer"]["library_path"])' "$MANIFEST_FILE"
    LIB_REL="$CAPTURED_OUTPUT"
    run_quiet "$VENV_PYTHON" -c 'import os, sys; print(os.path.realpath(os.path.join(sys.argv[1], sys.argv[2])))' "$VULKAN_LAYER_DIR" "$LIB_REL"
    LIB_ABS="$CAPTURED_OUTPUT"
    [[ -f "$LIB_ABS" ]] || die "Manifest library target missing: $LIB_ABS"
    run_quiet "$VENV_PYTHON" - "$MANIFEST_FILE" "$LIB_ABS" <<'PY'
import json
import os
import sys

manifest_path = sys.argv[1]
layer = json.load(open(manifest_path))["layer"]
if layer["name"] != "VK_LAYER_GAMestat_frame_capture":
    raise SystemExit("unexpected layer name: %s" % layer["name"])
resolved = os.path.realpath(os.path.join(os.path.dirname(manifest_path), layer["library_path"]))
if resolved != os.path.realpath(sys.argv[2]):
    raise SystemExit("manifest library path mismatch: %s" % resolved)
PY
    if have_cmd ldd && ldd "$LIB_ABS" 2>/dev/null | grep -q 'not found'; then
        die "Vulkan layer has unresolved shared libraries: $LIB_ABS"
    fi
    print_success "Manifest: $MANIFEST_FILE"
    print_success "Library: $LIB_ABS (relative path resolved from manifest)"
    finish_step OK
else
    print_warning "Vulkan layer absent; manifest skipped"
    finish_step SKIP
fi

start_step "Initializing configuration"
CONFIG_FILE="$PROJECT_ROOT/config/config"
if [[ -e "$CONFIG_FILE" ]]; then
    print_info "Existing configuration preserved: $CONFIG_FILE"
elif [[ -f "$PROJECT_ROOT/config/config-example" ]]; then
    cp -n -- "$PROJECT_ROOT/config/config-example" "$CONFIG_FILE"
    print_success "Configuration created from config-example: $CONFIG_FILE"
else
    print_warning "config-example missing; defaults used"
fi
finish_step OK

start_step "Installing launcher"
BIN_DIR="$HOME/.local/bin"
LAUNCHER="$BIN_DIR/gamestat"
mkdir -p "$BIN_DIR"
{
    printf '%s\n' '#!/usr/bin/env bash' 'set -euo pipefail' '# Generated by install.sh.'
    printf 'export GAMESTAT_ROOT=%q\n' "$PROJECT_ROOT"
    printf 'exec %q "$@"\n' "$FRONTEND_BIN"
} > "$LAUNCHER"
chmod +x "$LAUNCHER"
print_success "Launcher: $LAUNCHER"
finish_step OK

start_step "Verifying installed components"
VERIFY_FAILED=0
verify_file() {
    local label="$1" path="$2" mode="$3"
    if { [[ "$mode" == x && -x "$path" ]] || [[ "$mode" == f && -f "$path" ]]; }; then
        print_success "$label: $path"
    else
        print_error "$label missing or not accessible: $path"
        VERIFY_FAILED=1
    fi
}
verify_file "Frontend executable" "$FRONTEND_BIN" x
verify_file "Backend interpreter" "$VENV_PYTHON" x
verify_file "Configuration" "$CONFIG_FILE" f
verify_file "Launcher" "$LAUNCHER" x
verify_file "Frame capture core" "$FRAME_BUILD/libgamestat_event.so" f
if ((VULKAN_BUILT)); then
    verify_file "Vulkan layer (build)" "$FRAME_BUILD/libgamestat_vulkan_layer.so" f
    verify_file "Vulkan layer (installed)" "$LIB_ABS" f
    verify_file "Vulkan layer manifest" "$MANIFEST_FILE" f
else
    print_warning "Vulkan layer skipped (optional)"
fi
if ((GLX_BUILT)); then
    verify_file "GLX interceptor" "$FRAME_BUILD/libgamestat_opengl_intercept.so" f
else
    print_warning "GLX interceptor skipped (optional)"
fi
if ((EGL_BUILT)); then
    verify_file "EGL interceptor" "$FRAME_BUILD/libgamestat_egl_intercept.so" f
else
    print_warning "EGL interceptor skipped (optional)"
fi
if ((VERIFY_FAILED)); then
    die "Final verification failed"
fi
finish_step OK

print_section "INSTALLATION COMPLETE"
printf "  ${GREEN}${BOLD}RESULT${RESET}    OK\n"
printf "  ${GREEN}${BOLD}LAUNCHER${RESET}  gamestat\n"
printf "  ${GRAY}Binary${RESET}     %s\n" "$FRONTEND_BIN"
printf "  ${GRAY}Backend${RESET}    %s\n" "$VENV_PYTHON"
printf "  ${GRAY}Config${RESET}     %s\n" "$CONFIG_FILE"
printf "  ${GRAY}Launcher${RESET}   %s\n" "$LAUNCHER"
printf "  ${GRAY}Capture${RESET}    %s\n" "$FRAME_BUILD"
if ((VULKAN_BUILT)); then
    printf "  ${GRAY}Vulkan${RESET}     %s\n" "$LIB_ABS"
    printf "  ${GRAY}Manifest${RESET}   %s\n" "$MANIFEST_FILE"
fi
