#!/usr/bin/env bash
# GameStat installer
# Builds the backend, frame capture module and overlay, registers the Vulkan layer,
# creates the user config and installs the `gamestat` launcher.
# Safe to run again: the user config is never overwritten.
#
# Usage: ./install.sh [-y|--yes]
#   -y, --yes   answer "yes" to every question (system packages, uv)

set -Eeuo pipefail

PROJECT_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
ORIGINAL_PATH="$PATH"

ASSUME_YES=0
for arg in "$@"; do
    case "$arg" in
        -y|--yes) ASSUME_YES=1 ;;
        -h|--help) sed -n '2,10p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $arg (try --help)" >&2; exit 2 ;;
    esac
done

# Terminal colors (off when not a terminal or NO_COLOR is set)
if [[ -t 1 && -z "${NO_COLOR:-}" ]]; then
    RESET=$'\033[0m'; BOLD=$'\033[1m'
    GREEN=$'\033[38;5;78m'; GRAY=$'\033[38;5;245m'; RED=$'\033[38;5;203m'; YELLOW=$'\033[38;5;221m'
else
    RESET=""; BOLD=""; GREEN=""; GRAY=""; RED=""; YELLOW=""
fi
[[ -t 1 ]] && IS_TTY=1 || IS_TTY=0

# Progress
TOTAL_STEPS=8
CURRENT_STEP=0
STEP_DESC=""
STEP_WARNINGS=()
STEP_REPORTED=0
CAPTURED_OUTPUT=""

clear_line() { ((IS_TTY)) && printf '\r\033[K' || true; }

step_line() {  # step_line STATUS COLOR
    local joined
    clear_line
    local icon="✔"
    [[ "$1" == SKIP ]] && icon="–"
    [[ "$1" == FAILED ]] && icon="✖"
    printf "  %s%s%s %s[%02d/%02d]%s %-38s %s%s%s" "$2" "$BOLD" "$icon" "$GRAY" "$CURRENT_STEP" "$TOTAL_STEPS" "$RESET" \
        "$STEP_DESC" "$2" "$1" "$RESET"
    if ((${#STEP_WARNINGS[@]})); then
        printf -v joined '%s; ' "${STEP_WARNINGS[@]}"
        printf " %s[WARN: %s]%s" "$YELLOW" "${joined%; }" "$RESET"
    fi
    printf '\n'
}

start_step() {
    ((++CURRENT_STEP))
    STEP_DESC="$1"
    STEP_WARNINGS=()
    STEP_REPORTED=0
    # Shown while the step runs; replaced by the result line when it finishes
    ((IS_TTY)) && printf "  %s·%s %s[%02d/%02d]%s %-38s %s...%s" "$GRAY" "$RESET" "$GRAY" "$CURRENT_STEP" "$TOTAL_STEPS" "$RESET" \
        "$STEP_DESC" "$GRAY" "$RESET" || true
}

finish_step() {
    ((STEP_REPORTED)) && return 0
    STEP_REPORTED=1
    case "${1:-OK}" in
        OK)     step_line "OK" "$GREEN" ;;
        SKIP)   step_line "SKIP" "$YELLOW" ;;
        FAILED) step_line "FAILED" "$RED" ;;
    esac
}

print_warning() { STEP_WARNINGS+=("$1"); }
print_error()   { clear_line; printf "  %s[FAIL]%s %s\n" "$RED" "$RESET" "$1" >&2; }

on_error() {
    local code=$?
    finish_step FAILED
    print_error "Installation aborted at line $1 (exit $code)"
    exit "$code"
}

die() {
    finish_step FAILED
    print_error "$1"
    exit 1
}

trap 'on_error $LINENO' ERR

# Helpers
have_cmd() { command -v "$1" >/dev/null 2>&1; }
pc_exists() { have_cmd pkg-config && pkg-config --exists "$@"; }

# Yes/no question. "Yes" with --yes; "no" when there is no terminal to answer on.
ask() {
    ((ASSUME_YES)) && return 0
    [[ -t 0 && -t 1 ]] || return 1
    local reply
    clear_line
    read -r -p "  ${YELLOW}?${RESET} $1 [Y/n] " reply || return 1
    [[ -z "$reply" || "$reply" =~ ^[Yy]([Ee][Ss])?$ ]]
}

# Progress bar shown while a command runs: real percentage when the command prints one
# (cmake --build), otherwise a sweeping segment. Output is kept and shown only on failure.
BAR_WIDTH=16
HIDE_CURSOR=$'\033[?25l'; SHOW_CURSOR=$'\033[?25h'
LOG_FILE="$(mktemp)"
CHILD_PID=""
PCT=""

cleanup() {
    [[ -n "$CHILD_PID" ]] && kill "$CHILD_PID" 2>/dev/null
    rm -f -- "$LOG_FILE"
    ((IS_TTY)) && printf '%s' "$SHOW_CURSOR"
    return 0
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

read_percent() {
    local line re_pct='\[ *([0-9]+)%\]' re_frac='\[([0-9]+)/([0-9]+)\]'
    PCT=""
    line="$(tail -n 5 "$LOG_FILE" 2>/dev/null | grep -Eo '\[ *[0-9]+%\]|\[[0-9]+/[0-9]+\]' | tail -n 1)" || true
    if [[ "$line" =~ $re_pct ]]; then
        PCT=$((10#${BASH_REMATCH[1]}))
    elif [[ "$line" =~ $re_frac ]] && ((10#${BASH_REMATCH[2]} > 0)); then
        PCT=$((10#${BASH_REMATCH[1]} * 100 / 10#${BASH_REMATCH[2]}))
    fi
    ((PCT > 100)) && PCT=100
    return 0
}

SPINNER=(⠋ ⠙ ⠹ ⠸ ⠼ ⠴ ⠦ ⠧ ⠇ ⠏)

draw_progress() {  # draw_progress PERCENT ELAPSED TICK
    local pct="$1" elapsed="$2" tick="$3" i bar="" label="    "
    local seg=4 period pos=0 filled=0
    if [[ -n "$pct" ]]; then
        filled=$((pct * BAR_WIDTH / 100))
        label="$(printf '%3d%%' "$pct")"
    else
        period=$((2 * (BAR_WIDTH - seg)))
        pos=$((tick % period))
        ((pos > BAR_WIDTH - seg)) && pos=$((period - pos))
    fi
    for ((i = 0; i < BAR_WIDTH; i++)); do
        if [[ -n "$pct" ]]; then
            if ((i < filled)); then bar+="${GREEN}━"
            elif ((i == filled)); then bar+="${GREEN}╸"
            else bar+="${GRAY}─"; fi
        elif ((i >= pos && i < pos + seg)); then bar+="${GREEN}━"
        else bar+="${GRAY}─"; fi
    done
    printf '\r\033[K  %s%s%s %s[%02d/%02d]%s %-38s %s%s %s%s %3ss%s' "$GREEN" "${SPINNER[tick % 10]}" "$RESET" \
        "$GRAY" "$CURRENT_STEP" "$TOTAL_STEPS" "$RESET" "$STEP_DESC" "$bar" "$RESET" "$GRAY" "$label" "$elapsed" "$RESET"
}

progress_wait() {
    local pid="$1" tick=0 start=$SECONDS
    PCT=""
    printf '%s' "$HIDE_CURSOR"
    while kill -0 "$pid" 2>/dev/null; do
        ((tick % 5 == 0)) && read_percent
        draw_progress "$PCT" $((SECONDS - start)) "$tick"
        tick=$((tick + 1))
        sleep 0.1
    done
    printf '%s' "$SHOW_CURSOR"
}

run_with_progress() {  # run_with_progress DISPLAY COMMAND [ARGS...]
    local display="$1" status=0
    shift
    : >"$LOG_FILE"
    if ((IS_TTY)); then
        "$@" </dev/null >"$LOG_FILE" 2>&1 &
        CHILD_PID=$!
        progress_wait "$CHILD_PID"
        wait "$CHILD_PID" || status=$?
        CHILD_PID=""
    else
        "$@" </dev/null >"$LOG_FILE" 2>&1 || status=$?
    fi
    CAPTURED_OUTPUT="$(<"$LOG_FILE")"
    if ((status)); then
        print_error "Command failed: $display"
        [[ -n "$CAPTURED_OUTPUT" ]] && printf '%s\n' "$CAPTURED_OUTPUT" >&2
        return "$status"
    fi
    return 0
}

run_quiet() {
    local quoted arg display=""
    for arg in "$@"; do
        printf -v quoted '%q' "$arg"
        display+="${display:+ }$quoted"
    done
    run_with_progress "$display" "$@"
}

run_quiet_script() {
    run_with_progress "$1" bash -o pipefail -c "$1"
}

# A CMake cache from another location (moved or renamed project) breaks the build
reset_stale_cache() {
    local build_dir="$1" source_dir="$2"
    if [[ -f "$build_dir/CMakeCache.txt" ]] &&
       ! grep -Fxq "CMAKE_HOME_DIRECTORY:INTERNAL=$source_dir" "$build_dir/CMakeCache.txt"; then
        print_warning "stale CMake cache regenerated"
        rm -f -- "$build_dir/CMakeCache.txt"
        rm -rf -- "$build_dir/CMakeFiles"
    fi
}

# ---------------------------------------------------------------- start
((IS_TTY)) && printf '\n'
printf "  %s%sGAMESTAT%s %s/ INSTALLER%s\n" "$GREEN" "$BOLD" "$RESET" "$GRAY" "$RESET"
printf "  %s%s%s\n\n" "$GRAY" "$PROJECT_ROOT" "$RESET"

# 1. System
start_step "Checking system"
[[ "$(uname -s)" == "Linux" ]] || die "GameStat installer supports Linux only"
for dir in back front frame-capture config; do
    [[ -d "$PROJECT_ROOT/$dir" ]] || die "Project layout incomplete: missing $dir/"
done
[[ -w "$PROJECT_ROOT" ]] || die "Project directory is not writable: $PROJECT_ROOT"

# Dear ImGui is a git submodule: a plain clone leaves imgui/ empty
imgui_ready() {
    [[ -f "$PROJECT_ROOT/imgui/imgui.cpp" && -f "$PROJECT_ROOT/imgui/backends/imgui_impl_vulkan.cpp" ]]
}
if ! imgui_ready; then
    if [[ -e "$PROJECT_ROOT/.git" ]] && have_cmd git; then
        ask "Dear ImGui sources are missing (git submodule). Download them now?" ||
            die "imgui/ is empty. Run: git submodule update --init --recursive"
        run_quiet git -C "$PROJECT_ROOT" submodule update --init --recursive imgui
        imgui_ready || die "imgui/ sources are still missing after the download"
    else
        die "imgui/ is empty. Clone with: git clone --recurse-submodules https://github.com/aamiroo/gamestat.git"
    fi
fi

PKG_MANAGER="unknown"
for candidate in apt-get dnf zypper pacman apk; do
    if have_cmd "$candidate"; then PKG_MANAGER="${candidate%-get}"; break; fi
done

# Required: toolchain, CMake, GLFW, Vulkan.  Optional: X11 (overlay above fullscreen games),
# GLX/EGL (OpenGL capture), vulkan-tools.
case "$PKG_MANAGER" in
    apt)    PKG_REQ=(build-essential cmake pkg-config libglfw3-dev libvulkan-dev)
            PKG_OPT=(libx11-dev libxext-dev libxrandr-dev libgl-dev libegl-dev vulkan-tools) ;;
    dnf)    PKG_REQ=(gcc-c++ make cmake pkgconf-pkg-config glfw-devel vulkan-devel)
            PKG_OPT=(libX11-devel libXext-devel libXrandr-devel mesa-libGL-devel mesa-libEGL-devel vulkan-tools) ;;
    zypper) PKG_REQ=(gcc-c++ make cmake pkg-config glfw3-devel vulkan-devel)
            PKG_OPT=(libX11-devel libXext-devel libXrandr-devel Mesa-libGL-devel Mesa-libEGL-devel vulkan-tools) ;;
    pacman) PKG_REQ=(base-devel cmake pkgconf glfw vulkan-headers vulkan-icd-loader)
            PKG_OPT=(libx11 libxext libxrandr mesa vulkan-tools) ;;
    apk)    PKG_REQ=(build-base cmake pkgconf glfw-dev vulkan-headers vulkan-loader-dev)
            PKG_OPT=(libx11-dev libxext-dev libxrandr-dev mesa-dev vulkan-tools) ;;
    *)      PKG_REQ=(); PKG_OPT=() ;;
esac
finish_step OK

# 2. System dependencies
start_step "Checking system dependencies"
NEED_REQ=0
NEED_OPT=0
{ have_cmd c++ && have_cmd make && have_cmd cmake && pc_exists glfw3 vulkan; } || NEED_REQ=1
{ pc_exists x11 xext xrandr && pc_exists gl && pc_exists egl; } || NEED_OPT=1

if ((NEED_REQ || NEED_OPT)); then
    PKGS=("${PKG_REQ[@]}")
    ((NEED_OPT)) && PKGS+=("${PKG_OPT[@]}")
    KIND="required"; ((NEED_REQ)) || KIND="optional (X11/GLX/EGL support)"

    SUDO=()
    ((EUID != 0)) && have_cmd sudo && SUDO=(sudo)

    if [[ "$PKG_MANAGER" == unknown ]]; then
        ((NEED_REQ)) && die "Unknown package manager: install the build tools, CMake, GLFW and Vulkan development files manually"
        print_warning "optional X11/GLX/EGL dev files missing"
    elif ((EUID != 0)) && ((${#SUDO[@]} == 0)); then
        ((NEED_REQ)) && die "Root access is required to install: ${PKGS[*]}"
        print_warning "optional X11/GLX/EGL dev files missing"
    elif ask "Install $KIND packages with $PKG_MANAGER (${PKGS[*]})?"; then
        if ((${#SUDO[@]})); then clear_line; "${SUDO[@]}" -v; fi
        case "$PKG_MANAGER" in
            apt)    run_quiet "${SUDO[@]}" apt-get update -qq
                    run_quiet "${SUDO[@]}" apt-get install -y --no-install-recommends "${PKGS[@]}" ;;
            dnf)    run_quiet "${SUDO[@]}" dnf install -y "${PKGS[@]}" ;;
            zypper) run_quiet "${SUDO[@]}" zypper --non-interactive install "${PKGS[@]}" ;;
            pacman) run_quiet "${SUDO[@]}" pacman -S --noconfirm --needed "${PKGS[@]}" ;;
            apk)    run_quiet "${SUDO[@]}" apk add --no-cache "${PKGS[@]}" ;;
        esac
    else
        ((NEED_REQ)) && die "Required packages not installed. Install manually: ${PKGS[*]}"
        print_warning "optional X11/GLX/EGL dev files skipped"
    fi
fi
{ have_cmd c++ && have_cmd make && have_cmd cmake && pc_exists glfw3 vulkan; } ||
    die "Build tools or GLFW/Vulkan development files still missing"
finish_step OK

# 3. Backend
start_step "Setting up backend (uv)"
export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
if ! have_cmd uv; then
    have_cmd curl || have_cmd wget || die "uv is missing, and curl or wget is needed to install it"
    ask "Install uv (https://astral.sh/uv/install.sh) into your home directory?" ||
        die "uv is required. Install it from https://docs.astral.sh/uv/ and run this again"
    if have_cmd curl; then
        run_quiet_script 'curl -LsSf https://astral.sh/uv/install.sh | sh'
    else
        run_quiet_script 'wget -qO- https://astral.sh/uv/install.sh | sh'
    fi
    export PATH="$HOME/.local/bin:$HOME/.cargo/bin:$PATH"
    have_cmd uv || die "uv installation failed"
fi
[[ -f "$PROJECT_ROOT/back/pyproject.toml" && -f "$PROJECT_ROOT/back/uv.lock" ]] ||
    die "back/pyproject.toml or back/uv.lock missing"
run_quiet uv --directory "$PROJECT_ROOT/back" sync --locked
VENV_PYTHON="$PROJECT_ROOT/back/.venv/bin/python"
[[ -x "$VENV_PYTHON" ]] || die "Backend environment missing: $VENV_PYTHON"
run_quiet "$VENV_PYTHON" -c 'import gamestat_capture, psutil, pynvml'
finish_step OK

JOBS="$(nproc 2>/dev/null || printf '1')"

# 4. Frontend
start_step "Building overlay"
FRONT_BUILD="$PROJECT_ROOT/front/build"
FRONTEND_BIN="$FRONT_BUILD/game_stat_overlay"
reset_stale_cache "$FRONT_BUILD" "$PROJECT_ROOT/front"
run_quiet cmake -S "$PROJECT_ROOT/front" -B "$FRONT_BUILD" -DCMAKE_BUILD_TYPE=Release
run_quiet cmake --build "$FRONT_BUILD" --parallel "$JOBS"
[[ -x "$FRONTEND_BIN" ]] || die "Overlay was not built: $FRONTEND_BIN"
pc_exists x11 xext xrandr || print_warning "no X11: overlay cannot rise above fullscreen games"
finish_step OK

# 5. Frame capture + Vulkan layer
start_step "Building frame capture + Vulkan layer"
FRAME_DIR="$PROJECT_ROOT/frame-capture"
FRAME_BUILD="$FRAME_DIR/build"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
[[ "$DATA_HOME" == /* ]] || DATA_HOME="$HOME/.local/share"
DATA_HOME="${DATA_HOME%/}"
LAYER_DIR="$DATA_HOME/vulkan/implicit_layer.d"
MANIFEST_FILE="$LAYER_DIR/VkLayer_GAMestat_frame_capture.json"
# The generated manifest points to ../../../lib relative to itself, so install under the
# parent of the data directory (default: ~/.local -> ~/.local/lib and ~/.local/share).
reset_stale_cache "$FRAME_BUILD" "$FRAME_DIR"
run_quiet cmake -S "$FRAME_DIR" -B "$FRAME_BUILD" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$(dirname -- "$DATA_HOME")" \
    -DCMAKE_INSTALL_DATADIR="$(basename -- "$DATA_HOME")" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DCMAKE_INSTALL_RPATH='$ORIGIN'
CONFIGURE_LOG="$CAPTURED_OUTPUT"
run_quiet cmake --build "$FRAME_BUILD" --parallel "$JOBS"
[[ -f "$FRAME_BUILD/libgamestat_event.so" ]] || die "Frame capture core was not built"

INSTALL_LIB_DIR="$(dirname -- "$DATA_HOME")/lib"
LIB_ABS=""
if [[ -f "$FRAME_BUILD/libgamestat_vulkan_layer.so" ]]; then
    run_quiet cmake --install "$FRAME_BUILD"
    [[ -f "$MANIFEST_FILE" ]] || die "Layer manifest was not installed: $MANIFEST_FILE"
    # The library path in the manifest must resolve to a file whose dependencies are found
    run_quiet "$VENV_PYTHON" -c 'import json, os, sys
m = sys.argv[1]
lib = json.load(open(m))["layer"]["library_path"]
print(os.path.realpath(os.path.join(os.path.dirname(m), lib)))' "$MANIFEST_FILE"
    LIB_ABS="$CAPTURED_OUTPUT"
    [[ -f "$LIB_ABS" ]] || die "Manifest points to a missing library: $LIB_ABS"
    [[ -f "$INSTALL_LIB_DIR/libgamestat_event.so" ]] || die "Frame capture event library was not installed: $INSTALL_LIB_DIR/libgamestat_event.so"
    if have_cmd ldd && ldd "$LIB_ABS" 2>/dev/null | grep -q 'not found'; then
        die "Vulkan layer has unresolved libraries: $LIB_ABS"
    fi
    if have_cmd ldd && ldd "$INSTALL_LIB_DIR/libgamestat_event.so" 2>/dev/null | grep -q 'not found'; then
        die "Frame capture event library has unresolved dependencies: $INSTALL_LIB_DIR/libgamestat_event.so"
    fi
else
    print_warning "Vulkan layer not built (Vulkan games get no FPS)"
fi
grep -q "GLX development files not found" <<<"$CONFIGURE_LOG" && print_warning "GLX capture skipped"
grep -q "EGL development files not found" <<<"$CONFIGURE_LOG" && print_warning "EGL capture skipped"
finish_step OK

# 6. User config
start_step "Creating user config"
CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
[[ "$CONFIG_HOME" == /* ]] || CONFIG_HOME="$HOME/.config"
USER_CONFIG="${CONFIG_HOME%/}/gamestat/config"
if [[ -e "$USER_CONFIG" ]]; then
    finish_step SKIP   # existing config is kept
else
    [[ -f "$PROJECT_ROOT/config/config-example" ]] || die "config/config-example is missing"
    mkdir -p -- "$(dirname -- "$USER_CONFIG")"
    cp -- "$PROJECT_ROOT/config/config-example" "$USER_CONFIG"
    finish_step OK
fi

# 7. Launcher
start_step "Installing launcher"
BIN_DIR="$HOME/.local/bin"
LAUNCHER="$BIN_DIR/gamestat"
[[ -f "$PROJECT_ROOT/gamestat" ]] || die "gamestat script is missing from the project"
chmod +x "$PROJECT_ROOT/gamestat"
mkdir -p -- "$BIN_DIR"
ln -sf -- "$PROJECT_ROOT/gamestat" "$LAUNCHER"
case ":$ORIGINAL_PATH:" in
    *":$BIN_DIR:"*) ;;
    *) print_warning "~/.local/bin is not in PATH" ;;
esac
finish_step OK

# 8. Verify
start_step "Verifying installation"
for file in "$FRONTEND_BIN" "$VENV_PYTHON" "$LAUNCHER" "$FRAME_BUILD/libgamestat_event.so" "$USER_CONFIG"; do
    [[ -e "$file" ]] || die "Missing after install: $file"
done
if [[ -n "${LIB_ABS:-}" ]]; then
    for file in "$MANIFEST_FILE" "$LIB_ABS" "$INSTALL_LIB_DIR/libgamestat_event.so"; do
        [[ -e "$file" ]] || die "Missing after install: $file"
    done
    run_quiet "$VENV_PYTHON" -c 'import json, os, sys
m = sys.argv[1]
lib = json.load(open(m))["layer"]["library_path"]
p = os.path.realpath(os.path.join(os.path.dirname(m), lib))
assert os.path.isfile(p), p
print(p)' "$MANIFEST_FILE"
    if have_cmd ldd && ldd "$LIB_ABS" 2>/dev/null | grep -q 'not found'; then
        die "Vulkan layer has unresolved libraries: $LIB_ABS"
    fi
fi
finish_step OK

# Summary
printf "\n  %s%sDone.%s\n\n" "$GREEN" "$BOLD" "$RESET"
printf "  %sRun a game%s   gamestat ./your-game\n" "$GRAY" "$RESET"
printf "  %sSteam%s        gamestat %%command%%\n" "$GRAY" "$RESET"
printf "  %sConfig%s       %s\n\n" "$GRAY" "$RESET" "$USER_CONFIG"