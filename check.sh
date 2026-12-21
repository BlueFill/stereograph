#!/usr/bin/env bash
set -uo pipefail

# Static and dynamic checks for memory errors and undefined behaviour.
# Usage: ./check.sh [few|standard|aggressive] [--install] [--quick] [--offline] [-h]
#   --install  install missing system/Python tools automatically
#   --quick    static checks only (no ASan/Valgrind run)
#   --offline  no downloads (use only locally available tools)
#   few        focused checks with high-confidence findings
#   standard   broad checks (default)
#   aggressive all scanner checks and full, untruncated output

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
MODE=standard
MODE_SET=0
for arg in "$@"; do
    case "$arg" in
        few|standard|aggressive)
            if ((MODE_SET)); then
                echo "Only one check profile may be selected." >&2
                exit 2
            fi
            MODE="$arg"
            MODE_SET=1
            ;;
        --install) DO_INSTALL=1 ;;
        --quick) QUICK=1 ;;
        --offline) OFFLINE=1 ;;
        -h|--help)
            echo "Usage: $0 [few|standard|aggressive] [--install] [--quick] [--offline]"
            exit 0
            ;;
        *) echo "Unknown option: $arg" >&2; exit 2 ;;
    esac
done

case "$MODE" in
    few)
        PATTERN_PROFILE=few
        FLAWFINDER_MINLEVEL=4
        CPPCHECK_ENABLE=warning,performance,portability
        CPPCHECK_INCONCLUSIVE=0
        CPPCHECK_CHECKLEVEL=exhaustive
        CPPCHECK_QUIET=1
        TIDY_CHECKS='-*,bugprone-assignment-in-if-condition,bugprone-implicit-widening-of-multiplication-result,performance-*,-performance-type-promotion-in-math-fn,clang-analyzer-*,-clang-analyzer-optin.taint.TaintedAlloc,-clang-analyzer-security.insecureAPI.DeprecatedOrUnsafeBufferHandling'
        AGGRESSIVE_ANALYZER=0
        FULL_OUTPUT=0
        ;;
    standard)
        PATTERN_PROFILE=standard
        FLAWFINDER_MINLEVEL=1
        CPPCHECK_ENABLE=all
        CPPCHECK_INCONCLUSIVE=1
        CPPCHECK_CHECKLEVEL=
        CPPCHECK_QUIET=0
        TIDY_CHECKS='-*,bugprone-*,cert-*,performance-*,clang-analyzer-*'
        AGGRESSIVE_ANALYZER=0
        FULL_OUTPUT=0
        ;;
    aggressive)
        PATTERN_PROFILE=aggressive
        FLAWFINDER_MINLEVEL=1
        CPPCHECK_ENABLE=all
        CPPCHECK_INCONCLUSIVE=1
        CPPCHECK_CHECKLEVEL=exhaustive
        CPPCHECK_QUIET=0
        TIDY_CHECKS='*'
        AGGRESSIVE_ANALYZER=1
        FULL_OUTPUT=1
        ;;
esac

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
show_log() {
    local file="$1" lines="$2"
    if ((FULL_OUTPUT)); then
        cat "$file"
    else
        sed -n "1,${lines}p" "$file"
    fi
}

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
SRC=(stereograph.c renderer.c gfxio.c video.c)
SRCALL=(stereograph.c renderer.c gfxio.c video.c stereograph.h renderer.h gfxio.h globals.h)

CFLAGS_BASE=(-std=gnu11 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wundef -Wcast-align \
             -Wstrict-prototypes -Wmissing-prototypes -Wnull-dereference -Wjump-misses-init \
             -Wvla -O1 -g -fno-omit-frame-pointer -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI)

###############################################################################
# Before compilation: source-only checks (Rust-like: dangerous constructs)
###############################################################################

section "1) Source patterns without compiling (unsafe constructs)"

PATTERN_LOG="$WORKDIR/patterns.log"
: > "$PATTERN_LOG"

case "$PATTERN_PROFILE" in
    few)
        PAT_NAMES=(
            "strcpy/strcat/sprintf/gets (unchecked buffer operations)"
            "system() (shell invocation)"
            "atoi/atof/atol (no error checking)"
            "rindex() (deprecated, not portable)"
            "png_ptr-> (direct access to opaque libpng struct)"
        )
        PAT_REGEX=(
            '\b(strcpy|strcat|sprintf|vsprintf|gets)[[:space:]]*\('
            '\bsystem[[:space:]]*\('
            '\b(atol|atoll|atoi|atof)[[:space:]]*\('
            '\brindex[[:space:]]*\('
            'png_ptr->'
        )
        ;;
    standard)
        PAT_NAMES=(
            "strcpy/strcat/sprintf/gets (unchecked buffer operations)"
            "system() (shell invocation)"
            "atoi/atof/atol (no error checking)"
            "malloc/calloc/realloc (allocation - check return value!)"
            "rindex() (deprecated, not portable)"
            "png_ptr-> (direct access to opaque libpng struct)"
            "fgetc() in PPM path (EOF not checked)"
        )
        PAT_REGEX=(
            '\b(strcpy|strcat|sprintf|vsprintf|gets)[[:space:]]*\('
            '\bsystem[[:space:]]*\('
            '\b(atol|atoll|atoi|atof)[[:space:]]*\('
            '\b(malloc|calloc|realloc)[[:space:]]*\('
            '\brindex[[:space:]]*\('
            'png_ptr->'
            'fgetc[[:space:]]*\('
        )
        ;;
    aggressive)
        PAT_NAMES=(
            "unbounded string and formatted input/output functions"
            "shell execution"
            "unchecked numeric conversions"
            "allocation and deallocation calls (manual validation required)"
            "memory copy and set functions (manual bounds review required)"
            "formatted input functions"
            "deprecated or opaque API usage"
            "byte-at-a-time input (EOF handling required)"
        )
        PAT_REGEX=(
            '\b(strcpy|strcat|sprintf|vsprintf|gets|strncpy|strncat)[[:space:]]*\('
            '\b(system|popen|execl|execv|execvp)[[:space:]]*\('
            '\b(atol|atoll|atoi|atof)[[:space:]]*\('
            '\b(malloc|calloc|realloc|free)[[:space:]]*\('
            '\b(memcpy|memmove|memset)[[:space:]]*\('
            '\b(scanf|fscanf|sscanf|vscanf|vfscanf|vsscanf)[[:space:]]*\('
            '\b(rindex|png_ptr->)'
            '\b(fgetc|getc)[[:space:]]*\('
        )
        ;;
esac
for i in "${!PAT_NAMES[@]}"; do
    grep -nEH "${PAT_REGEX[$i]}" "${SRCALL[@]}" >> "$PATTERN_LOG" 2>/dev/null || true
done
if [[ -s "$PATTERN_LOG" ]]; then
    warn "Dangerous patterns found ($(grep -cE ':' "$PATTERN_LOG" || true) matches):"
    show_log "$PATTERN_LOG" 120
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
    SEMGREP_ARGS=(scan --config "$RULES" --metrics=off --error)
    if ((!FULL_OUTPUT)); then
        SEMGREP_ARGS+=(--quiet)
    fi
    "$SEMGREP" "${SEMGREP_ARGS[@]}" \
        "${SRCALL[@]}" >"$SEM_LOG" 2>&1 || true
    if [[ -s "$SEM_LOG" ]]; then
        warn "semgrep reported findings:"
        show_log "$SEM_LOG" 160
    else
        ok "semgrep: no findings"
    fi
else
    warn "semgrep not available (use --install to install it)"
fi

section "3) flawfinder (minimum level $FLAWFINDER_MINLEVEL)"

FLAWFINDER="$(python_tool flawfinder flawfinder || true)"
if [[ -n "$FLAWFINDER" && -x "$FLAWFINDER" ]]; then
    FF_LOG="$WORKDIR/flawfinder.log"
    FLAW_ARGS=(--minlevel "$FLAWFINDER_MINLEVEL")
    if ((!FULL_OUTPUT)); then
        FLAW_ARGS+=(--quiet)
    fi
    "$FLAWFINDER" "${FLAW_ARGS[@]}" "${SRCALL[@]}" >"$FF_LOG" 2>&1 || true
    if grep -q 'No hits found' "$FF_LOG"; then
        ok "flawfinder: no findings at level $FLAWFINDER_MINLEVEL"
    else
        warn "flawfinder reported findings:"
        show_log "$FF_LOG" 160
    fi
else
    warn "flawfinder not available (use --install to install it)"
fi

section "4) cppcheck ($CPPCHECK_ENABLE checks)"

if command -v cppcheck >/dev/null 2>&1; then
    CPPC_LOG="$WORKDIR/cppcheck.log"
    CPPCHECK_ARGS=(--enable="$CPPCHECK_ENABLE" --force --inline-suppr)
    if ((CPPCHECK_INCONCLUSIVE)); then
        CPPCHECK_ARGS+=(--inconclusive)
    fi
    if [[ -n "$CPPCHECK_CHECKLEVEL" ]]; then
        CPPCHECK_ARGS+=(--check-level="$CPPCHECK_CHECKLEVEL")
    fi
    if ((CPPCHECK_QUIET)); then
        CPPCHECK_ARGS+=(--quiet)
    fi
    cppcheck "${CPPCHECK_ARGS[@]}" \
        --suppress=missingIncludeSystem --suppress=unusedFunction \
        --std=c11 -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI \
        "${SRC[@]}" >"$CPPC_LOG" 2>&1 || true
    if [[ -s "$CPPC_LOG" ]]; then
        warn "cppcheck reported findings:"
        show_log "$CPPC_LOG" 200
    else
        ok "cppcheck: no findings"
    fi
else
    warn "cppcheck missing: sudo apt-get install cppcheck (or use --install)"
fi

section "5) clang-tidy ($MODE profile)"

TIDY="$(command -v clang-tidy || true)"
if [[ -z "$TIDY" && -x /usr/bin/clang-tidy ]]; then TIDY=/usr/bin/clang-tidy; fi
if [[ -n "$TIDY" ]]; then
    TIDY_LOG="$WORKDIR/clang-tidy.log"
    : > "$TIDY_LOG"
    for src in "${SRC[@]}"; do
        TIDY_ARGS=("$TIDY" "$src")
        if ((!FULL_OUTPUT)); then
            TIDY_ARGS+=(--quiet)
        fi
        TIDY_ARGS+=(
                -checks="$TIDY_CHECKS"
            -- -std=gnu11 -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI
        )
        "${TIDY_ARGS[@]}" >>"$TIDY_LOG" 2>&1 || true
    done
    if [[ -s "$TIDY_LOG" ]]; then
        warn "clang-tidy reported findings:"
        show_log "$TIDY_LOG" 200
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
        show_log "$WARNLOG" 160
    else
        ok "no compiler warnings"
    fi
else
    fail "syntax/include errors:"
    show_log "$WARNLOG" 160
fi

section "7) GCC -fanalyzer (static memory/null-pointer analysis)"

ANALYZER_LOG="$WORKDIR/analyzer.log"
if gcc -fanalyzer -std=gnu11 -O1 -g -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI -fsyntax-only "${SRC[@]}" 2>"$ANALYZER_LOG"; then
    ACOUNT=$(grep -c 'warning:' "$ANALYZER_LOG" || true)
    if ((ACOUNT > 0)); then
        warn "-fanalyzer reported $ACOUNT warnings:"
        show_log "$ANALYZER_LOG" 200
    else
        ok "-fanalyzer: no findings"
    fi
else
    warn "-fanalyzer run failed:"
    show_log "$ANALYZER_LOG" 100
fi

section "8) clang --analyze (additional static analysis)"

CLANG="$(command -v clang || true)"
if [[ -n "$CLANG" ]]; then
    CLANG_LOG="$WORKDIR/clang.log"
    CLANG_ARGS=(--analyze -Xclang -analyzer-output=text -std=gnu11 \
        -Dlinux -DSTEREOGRAPH_ONLY -DX11GUI)
    if ((AGGRESSIVE_ANALYZER)); then
        CLANG_ARGS+=(-Xclang -analyzer-checker=alpha -Xclang -analyzer-checker=optin.taint)
    fi
    if "$CLANG" "${CLANG_ARGS[@]}" "${SRC[@]}" 2>"$CLANG_LOG"; then
        CCOUNT=$(grep -c 'warning:' "$CLANG_LOG" || true)
        if ((CCOUNT > 0)); then
            warn "clang analyzer reported $CCOUNT warnings:"
            show_log "$CLANG_LOG" 200
        else
            ok "clang analyzer: no findings"
        fi
    else
        warn "clang analyzer run failed:"
        show_log "$CLANG_LOG" 120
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
            show_log "$ASAN_LOG" 220
        else
            warn "ASan test exited with rc=$RC without a clear sanitizer report:"
            show_log "$ASAN_LOG" 100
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
            show_log "$REG_LOG" 220
        else
            ok "Regression case without sanitizer report (rc=$RC)"
        fi
    else
        fail "ASan build failed:"
        show_log "$WORKDIR/asan-build.log" 140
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
        show_log "$VG_LOG" 140
    else
        fail "Valgrind reported errors (rc=$RC):"
        show_log "$VG_LOG" 220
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
