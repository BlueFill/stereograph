#!/usr/bin/env bash
set -uo pipefail

# Static and dynamic checks for memory errors and undefined behaviour.
# Usage: ./check.sh [--install] [--quick] [--offline] [-h]
#   --install  install missing system/Python tools automatically
#   --quick    static checks only (no ASan/Valgrind run)
#   --offline  no downloads (use only locally available tools)

ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

WORKDIR="${TMPDIR:-/tmp}/stereograph-check-$$"
mkdir -p "$WORKDIR"
trap 'rm -rf "$WORKDIR"' EXIT

TOOLCACHE="${XDG_CACHE_HOME:-${HOME:-/tmp}/.cache}/stereograph-check"
VENV="$TOOLCACHE/venv"

DO_INSTALL=0
QUICK=0
OFFLINE=0
for arg in "$@"; do
    case "$arg" in
        --install) DO_INSTALL=1 ;;
        --quick) QUICK=1 ;;
        --offline) OFFLINE=1 ;;
        -h|--help)
            echo "Usage: $0 [--install] [--quick] [--offline]"
            exit 0
            ;;
        *) echo "Unknown option: $arg" >&2; exit 2 ;;
    esac
done

HAS_SUDO=0
if command -v sudo >/dev/null 2>&1 && sudo -n true 2>/dev/null; then
    HAS_SUDO=1
fi

RED=''; GREEN=''; YELLOW=''; BLUE=''; NC=''
if [[ -t 1 ]]; then
    RED=$'\033[31m'; GREEN=$'\033[32m'; YELLOW=$'\033[33m'; BLUE=$'\033[34m'; NC=$'\033[0m'
fi

ISSUES=0
section() { echo; echo "${BLUE}=== $* ===${NC}"; }
ok() { echo "${GREEN}[OK]${NC} $*"; }
warn() { echo "${YELLOW}[WARN]${NC} $*"; ISSUES=$((ISSUES+1)); }
fail() { echo "${RED}[FAIL]${NC} $*"; ISSUES=$((ISSUES+1)); }
info() { echo "${BLUE}[INFO]${NC} $*"; }

install_system_pkgs() {
    local pkg
    local missing=()
    for pkg in "$@"; do
        command -v "$pkg" >/dev/null 2>&1 || missing+=("$pkg")
    done
    ((${#missing[@]} == 0)) && return 0
    ((OFFLINE)) && return 1

    echo "${YELLOW}Installing system tools: ${missing[*]}${NC}" >&2
    if command -v apt-get >/dev/null 2>&1; then
        if ((HAS_SUDO)); then
            sudo apt-get update -qq && sudo apt-get install -y -qq "${missing[@]}" || return 1
        elif [[ ${EUID:-$(id -u)} -eq 0 ]]; then
            apt-get update -qq && apt-get install -y -qq "${missing[@]}" || return 1
        else
            echo "No root/sudo: sudo apt-get install ${missing[*]}" >&2; return 1
        fi
    elif command -v apk >/dev/null 2>&1; then
        if ((HAS_SUDO)) || [[ ${EUID:-$(id -u)} -eq 0 ]]; then
            (sudo -n true 2>/dev/null && sudo apk add --no-cache "${missing[@]}") || apk add --no-cache "${missing[@]}" || return 1
        else
            echo "No root/sudo: apk add ${missing[*]}" >&2; return 1
        fi
    elif command -v dnf >/dev/null 2>&1; then
        if ((HAS_SUDO)) || [[ ${EUID:-$(id -u)} -eq 0 ]]; then
            (sudo -n true 2>/dev/null && sudo dnf install -y "${missing[@]}") || dnf install -y "${missing[@]}" || return 1
        else
            echo "No root/sudo: sudo dnf install -y ${missing[*]}" >&2; return 1
        fi
    elif command -v pacman >/dev/null 2>&1; then
        if ((HAS_SUDO)) || [[ ${EUID:-$(id -u)} -eq 0 ]]; then
            (sudo -n true 2>/dev/null && sudo pacman -S --noconfirm --needed "${missing[@]}") || pacman -S --noconfirm --needed "${missing[@]}" || return 1
        else
            echo "No root/sudo: sudo pacman -S --needed ${missing[*]}" >&2; return 1
        fi
    else
        echo "No supported package manager. Please install: ${missing[*]}" >&2
        return 1
    fi
}

ensure_venv() {
    [[ -x "$VENV/bin/python" ]] && return 0
    command -v python3 >/dev/null 2>&1 || return 1
    mkdir -p "$TOOLCACHE"
    python3 -m venv "$VENV" >/dev/null 2>&1 || return 1
    return 0
}

# Print the path to a Python tool; install it into the cache if necessary.
python_tool() {
    local cmd="$1" pkg="$2"
    if command -v "$cmd" >/dev/null 2>&1; then
        command -v "$cmd"
        return 0
    fi
    if [[ -x "$VENV/bin/$cmd" ]]; then
        echo "$VENV/bin/$cmd"
        return 0
    fi
    ((OFFLINE)) && return 1
    ensure_venv || return 1
    echo "${YELLOW}Installing $pkg via pip into $TOOLCACHE ...${NC}" >&2
    "$VENV/bin/pip" install --quiet --upgrade "$pkg" >/dev/null 2>&1 || return 1
    echo "$VENV/bin/$cmd"
}

if ((DO_INSTALL)); then
    install_system_pkgs clang cppcheck clang-tidy valgrind flawfinder >/dev/null 2>&1 || true
fi

CC="${CC:-gcc}"
LIBS=(-ljpeg -lpng -lz -lm -lX11 -ldl)
SRC=(stereograph.c renderer.c gfxio.c)
SRCALL=(stereograph.c renderer.c gfxio.c stereograph.h renderer.h gfxio.h globals.h)

CFLAGS_BASE=(-std=gnu11 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wundef -Wcast-align \
             -Wstrict-prototypes -Wmissing-prototypes -Wnull-dereference -Wjump-misses-init \
             -Wvla -O1 -g -fno-omit-frame-pointer -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI)

###############################################################################
# Before compilation: source-only checks (Rust-like: dangerous constructs)
###############################################################################

section "1) Source patterns without compiling (unsafe constructs)"

PATTERN_LOG="$WORKDIR/patterns.log"
: > "$PATTERN_LOG"

declare -a PAT_NAMES=(
    "strcpy/strcat/sprintf/gets (unchecked buffer operations)"
    "system() (shell invocation)"
    "atoi/atof/atol (no error checking)"
    "malloc/calloc/realloc (allocation - check return value!)"
    "rindex() (deprecated, not portable)"
    "png_ptr-> (direct access to opaque libpng struct)"
    "fgetc() in PPM path (EOF not checked)"
)
declare -a PAT_REGEX=(
    '\b(strcpy|strcat|sprintf|vsprintf|gets)[[:space:]]*\('
    '\bsystem[[:space:]]*\('
    '\b(atol|atoll|atoi|atof)[[:space:]]*\('
    '\b(malloc|calloc|realloc)[[:space:]]*\('
    '\brindex[[:space:]]*\('
    'png_ptr->'
    'fgetc[[:space:]]*\('
)
for i in "${!PAT_NAMES[@]}"; do
    grep -nEH "${PAT_REGEX[$i]}" "${SRCALL[@]}" >> "$PATTERN_LOG" 2>/dev/null || true
done
if [[ -s "$PATTERN_LOG" ]]; then
    warn "Dangerous patterns found ($(grep -cE ':' "$PATTERN_LOG" || true) matches):"
    sed -n '1,120p' "$PATTERN_LOG"
else
    ok "no dangerous patterns found"
fi

section "2) Semgrep (rule-based C security analysis, source only)"

SEMGREP="$(python_tool semgrep semgrep || true)"
RULES="$WORKDIR/semgrep.yml"
cat >"$RULES" <<'YAML'
rules:
  - id: c-unsafe-strcpy
    languages: [c]
    severity: WARNING
    message: "strcpy may overflow a buffer - use strncpy/snprintf"
    pattern: strcpy(...);
  - id: c-unsafe-strcat
    languages: [c]
    severity: WARNING
    message: "strcat may overflow a buffer - use strncat/snprintf"
    pattern: strcat(...);
  - id: c-unsafe-sprintf
    languages: [c]
    severity: WARNING
    message: "sprintf may overflow a buffer - use snprintf"
    pattern: sprintf(...);
  - id: c-system-call
    languages: [c]
    severity: WARNING
    message: "system() executes shell commands - validate input"
    pattern: system(...);
  - id: c-malloc-unchecked
    languages: [c]
    severity: WARNING
    message: "check the result of malloc/calloc/realloc before use"
    patterns:
      - pattern-either:
          - pattern: $V = malloc(...);
          - pattern: $V = calloc(...);
          - pattern: $V = realloc(...);
      - pattern-not: $V = $F(...);
  - id: c-oldstyle-function
    languages: [c]
    severity: WARNING
    message: "function definition without prototype (C89 style) - declare types explicitly"
    pattern: $TYPE $FUNC() { ... }
YAML

if [[ -n "$SEMGREP" && -x "$SEMGREP" ]]; then
    SEM_LOG="$WORKDIR/semgrep.log"
    "$SEMGREP" scan --config "$RULES" --metrics=off --quiet --error \
        "${SRCALL[@]}" >"$SEM_LOG" 2>&1 || true
    if [[ -s "$SEM_LOG" ]]; then
        warn "semgrep reported findings:"
        sed -n '1,160p' "$SEM_LOG"
    else
        ok "semgrep: no findings"
    fi
else
    warn "semgrep not available (use --install to install it)"
fi

section "3) flawfinder (source code vulnerability scan)"

FLAWFINDER="$(python_tool flawfinder flawfinder || true)"
if [[ -n "$FLAWFINDER" && -x "$FLAWFINDER" ]]; then
    FF_LOG="$WORKDIR/flawfinder.log"
    "$FLAWFINDER" --quiet --minlevel 1 "${SRCALL[@]}" >"$FF_LOG" 2>&1 || true
    if [[ -s "$FF_LOG" ]]; then
        warn "flawfinder reported findings:"
        sed -n '1,160p' "$FF_LOG"
    else
        ok "flawfinder: no findings"
    fi
else
    warn "flawfinder not available (use --install to install it)"
fi

section "4) cppcheck (deep static C analysis, incl. uninitializedVariable)"

if command -v cppcheck >/dev/null 2>&1; then
    CPPC_LOG="$WORKDIR/cppcheck.log"
    cppcheck --enable=all --inconclusive --force --inline-suppr \
        --suppress=missingIncludeSystem --suppress=unusedFunction \
        --std=c11 -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI \
        "${SRC[@]}" >"$CPPC_LOG" 2>&1 || true
    if [[ -s "$CPPC_LOG" ]]; then
        warn "cppcheck reported findings:"
        sed -n '1,200p' "$CPPC_LOG"
    else
        ok "cppcheck: no findings"
    fi
else
    warn "cppcheck missing: sudo apt-get install cppcheck (or use --install)"
fi

section "5) clang-tidy (bugprone/performance/cert - static, no binary)"

TIDY="$(command -v clang-tidy || true)"
if [[ -z "$TIDY" && -x /usr/bin/clang-tidy ]]; then TIDY=/usr/bin/clang-tidy; fi
if [[ -n "$TIDY" ]]; then
    TIDY_LOG="$WORKDIR/clang-tidy.log"
    : > "$TIDY_LOG"
    for src in "${SRC[@]}"; do
        "$TIDY" "$src" --quiet \
            -checks='-*,bugprone-*,cert-*,performance-*,clang-analyzer-*' \
            -- -std=gnu11 -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI >>"$TIDY_LOG" 2>&1 || true
    done
    if [[ -s "$TIDY_LOG" ]]; then
        warn "clang-tidy reported findings:"
        sed -n '1,200p' "$TIDY_LOG"
    else
        ok "clang-tidy: no findings"
    fi
else
    warn "clang-tidy missing: sudo apt-get install clang-tidy (or use --install)"
fi

###############################################################################
# Then: parser/compiler-based analysis (still no binary)
###############################################################################

section "6) Compiler warnings (extended warning flags, -fsyntax-only)"

WARNLOG="$WORKDIR/warnings.log"
if "$CC" "${CFLAGS_BASE[@]}" -fsyntax-only "${SRC[@]}" 2>"$WARNLOG"; then
    if [[ -s "$WARNLOG" ]]; then
        warn "Compiler warnings found ($(grep -c 'warning:' "$WARNLOG" || true)):"
        sed -n '1,160p' "$WARNLOG"
    else
        ok "no compiler warnings"
    fi
else
    fail "syntax/include errors:"
    sed -n '1,160p' "$WARNLOG"
fi

section "7) GCC -fanalyzer (static memory/null-pointer analysis)"

ANALYZER_LOG="$WORKDIR/analyzer.log"
if gcc -fanalyzer -std=gnu11 -O1 -g -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI -fsyntax-only "${SRC[@]}" 2>"$ANALYZER_LOG"; then
    ACOUNT=$(grep -c 'warning:' "$ANALYZER_LOG" || true)
    if ((ACOUNT > 0)); then
        warn "-fanalyzer reported $ACOUNT warnings:"
        sed -n '1,200p' "$ANALYZER_LOG"
    else
        ok "-fanalyzer: no findings"
    fi
else
    warn "-fanalyzer run failed:"
    sed -n '1,100p' "$ANALYZER_LOG"
fi

section "8) clang --analyze (additional static analysis)"

CLANG="$(command -v clang || true)"
if [[ -n "$CLANG" ]]; then
    CLANG_LOG="$WORKDIR/clang.log"
    if "$CLANG" --analyze -Xclang -analyzer-output=text -std=gnu11 \
        -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI "${SRC[@]}" 2>"$CLANG_LOG"; then
        CCOUNT=$(grep -c 'warning:' "$CLANG_LOG" || true)
        if ((CCOUNT > 0)); then
            warn "clang analyzer reported $CCOUNT warnings:"
            sed -n '1,200p' "$CLANG_LOG"
        else
            ok "clang analyzer: no findings"
        fi
    else
        warn "clang analyzer run failed:"
        sed -n '1,120p' "$CLANG_LOG"
    fi
else
    warn "clang missing: sudo apt-get install clang (or use --install)"
fi

###############################################################################
# Runtime checks (optional)
###############################################################################

section "9) AddressSanitizer + UBSan (runtime checks)"

if ((QUICK)); then
    warn "--quick: ASan/UBSan skipped"
else
    if "$CC" -std=gnu11 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
        -fno-sanitize-recover=all -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI \
        -o "$WORKDIR/stereograph-asan" "${SRC[@]}" "${LIBS[@]}" 2>"$WORKDIR/asan-build.log"; then
        ok "ASan binary built"
        printf 'P6\n8 1\n255\n' > "$WORKDIR/base.ppm"
        for _ in $(seq 1 8); do printf '\0\0\0' >> "$WORKDIR/base.ppm"; done
        printf 'P6\n1 1\n255\n\0\0\0' > "$WORKDIR/tex.ppm"

        ASAN_LOG="$WORKDIR/asan-run.log"
        ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
        UBSAN_OPTIONS=print_stacktrace=1 \
            "$WORKDIR/stereograph-asan" \
                -b "$WORKDIR/base.ppm" -t "$WORKDIR/tex.ppm" \
                -o "$WORKDIR/asan-out.ppm" -f ppm \
                >"$ASAN_LOG" 2>&1
        RC=$?
        if ((RC == 0)); then
            ok "ASan smoke test passed"
        elif grep -qE 'ERROR: AddressSanitizer|runtime error:|SUMMARY: UndefinedBehaviorSanitizer|ERROR: LeakSanitizer' "$ASAN_LOG"; then
            fail "ASan/UBSan reported memory/UB issues (rc=$RC):"
            sed -n '1,220p' "$ASAN_LOG"
        else
            warn "ASan test exited with rc=$RC without a clear sanitizer report:"
            sed -n '1,100p' "$ASAN_LOG"
        fi

        REG_LOG="$WORKDIR/asan-regression.log"
        : > "$REG_LOG"
        printf 'P6\n3 1\n255\n\0\0\0\0\0\0\0\0\0' > "$WORKDIR/reg-base.ppm"
        printf 'P6\n1 1\n255\n\0\0\0' > "$WORKDIR/reg-tex.ppm"
        ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 \
        UBSAN_OPTIONS=print_stacktrace=1 \
            "$WORKDIR/stereograph-asan" \
                -b "$WORKDIR/reg-base.ppm" -t "$WORKDIR/reg-tex.ppm" \
                -o "$WORKDIR/reg-out.ppm" -f ppm -x 3 \
                >>"$REG_LOG" 2>&1
        RC=$?
        if grep -qE 'ERROR: AddressSanitizer|runtime error:|SUMMARY: UndefinedBehaviorSanitizer|ERROR: LeakSanitizer' "$REG_LOG"; then
            fail "Regression case (init failure/cleanup) reported issues (rc=$RC):"
            sed -n '1,220p' "$REG_LOG"
        else
            ok "Regression case without sanitizer report (rc=$RC)"
        fi
    else
        fail "ASan build failed:"
        sed -n '1,140p' "$WORKDIR/asan-build.log"
    fi
fi

section "10) Valgrind (if installed)"

if ((QUICK)); then
    warn "--quick: Valgrind skipped"
elif command -v valgrind >/dev/null 2>&1 && [[ -x "$WORKDIR/stereograph-asan" ]]; then
    "$CC" -std=gnu11 -O0 -g -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI \
        -o "$WORKDIR/stereograph-vg" "${SRC[@]}" "${LIBS[@]}" 2>/dev/null
    VG_LOG="$WORKDIR/valgrind.log"
    valgrind --leak-check=full --error-exitcode=99 --errors-for-leak-kinds=definite \
        "$WORKDIR/stereograph-vg" \
        -b "$WORKDIR/base.ppm" -t "$WORKDIR/tex.ppm" -o "$WORKDIR/vg-out.ppm" -f ppm \
        >"$VG_LOG" 2>&1
    RC=$?
    if ((RC == 0)); then
        ok "Valgrind: no errors"
    elif grep -q 'ERROR SUMMARY: 0 errors' "$VG_LOG"; then
        warn "Valgrind rc=$RC, but 0 errors:"
        sed -n '1,140p' "$VG_LOG"
    else
        fail "Valgrind reported errors (rc=$RC):"
        sed -n '1,220p' "$VG_LOG"
    fi
else
    warn "valgrind missing: sudo apt-get install valgrind (or use --install)"
fi

echo
if ((ISSUES == 0)); then
    echo "${GREEN}Result: no issues found.${NC}"
    exit 0
else
    echo "${YELLOW}Result: $ISSUES warning(s)/problem(s) - see above.${NC}"
    exit 1
fi
