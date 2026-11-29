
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
TOTAL_STEPS=9
CURRENT_STEP=0

start_step() {
    ((++CURRENT_STEP))

    printf '\n'
    printf "  ${GREEN}${BOLD}[%02d/%02d]${RESET} %s\n" \
        "$CURRENT_STEP" "$TOTAL_STEPS" "$1"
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

print_info() {
    printf "  ${GRAY}[INFO]${RESET} %s\n" "$1"
}

print_success() {
    printf "  ${GREEN}[ OK ]${RESET} %s\n" "$1"
}

print_warning() {
    printf "  ${YELLOW}[WARN]${RESET} %s\n" "$1"
}

print_error() {
    printf "  ${RED}[FAIL]${RESET} %s\n" "$1" >&2
}

print_step() {
    printf '\n'
    printf "  ${GREEN}${BOLD}[%s]${RESET} %s\n" "$1" "$2"
}

# Start installer
print_header

print_section "INSTALLATION INITIALIZATION"

print_info "Project: $PROJECT_ROOT"
print_info "Platform: Linux"
print_success "Installer initialized"

start_step "Checking system requirements"
start_step "Checking required packages"
start_step "Checking Vulkan support"
