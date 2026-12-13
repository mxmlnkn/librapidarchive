#!/usr/bin/env bash
# Format C/C++ sources with uncrustify, Python sources with black, and check
# spelling with codespell when it is installed.
#
# Usage:
#   src/tests/format.sh [changed|all]
#
# "changed" formats all C/C++ and Python files that differ from HEAD, or, if
# the working tree is clean, the files touched by the current commit. "all"
# formats all tracked sources.

set -euo pipefail

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
git_cmd=${GIT:-git}
repo_root=$("$git_cmd" -C "$script_dir" rev-parse --show-toplevel)
config="${repo_root}/src/uncrustify.cfg"
uncrustify=${UNCRUSTIFY:-uncrustify}
mode=${1:-changed}

check_commit_message() {
    if ! "$git_cmd" -C "$repo_root" rev-parse --verify HEAD >/dev/null 2>&1; then
        return 0
    fi

    local message
    message=$("$git_cmd" -C "$repo_root" log -1 --format=%B)

    local status=0
    local line_number=0
    local line
    while IFS= read -r line || [ -n "$line" ]; do
        line_number=$((line_number + 1))
        if [[ "$line" =~ [[:space:]]$ ]]; then
            echo "error: commit message line ${line_number} has trailing whitespace" >&2
            status=1
        fi
        if [[ "$line" == *".  "* ]]; then
            echo "error: commit message line ${line_number} has two spaces after a dot" >&2
            status=1
        fi
        if [ "$line_number" -gt 1 ] && [ "${#line}" -gt 72 ]; then
            echo "error: commit message line ${line_number} is ${#line} columns." \
                 "Wrap the extended message at 72 columns" >&2
            status=1
        fi
    done <<< "$message"
    return "$status"
}

if ! command -v "$uncrustify" >/dev/null 2>&1; then
    echo "error: uncrustify not found" >&2
    exit 1
fi

tmp_dir=$(mktemp -d)
trap 'rm -rf "$tmp_dir"' EXIT

# Refuse to run with an uncrustify that silently ignores options. Older
# versions only warn about unknown options and otherwise format with a
# different style.
: > "${tmp_dir}/empty.cpp"
if ! config_messages=$("$uncrustify" -c "$config" --no-backup -f "${tmp_dir}/empty.cpp" 2>&1 >/dev/null); then
    echo "error: uncrustify could not parse ${config}" >&2
    echo "$config_messages" >&2
    exit 1
fi
if grep -q 'unknown option' <<< "$config_messages"; then
    echo "error: the installed uncrustify does not support all options in ${config}" >&2
    echo "       install version 0.78.1 or newer" >&2
    grep 'unknown option' <<< "$config_messages" >&2
    exit 1
fi

candidates=()
if [ "$mode" = all ]; then
    while IFS= read -r -d '' file; do
        candidates+=("$file")
    done < <("$git_cmd" -C "$repo_root" ls-files -z)
else
    while IFS= read -r -d '' file; do
        candidates+=("$file")
    done < <("$git_cmd" -C "$repo_root" diff --name-only --diff-filter=ACMR -z HEAD)

    if [ ${#candidates[@]} -eq 0 ]; then
        while IFS= read -r -d '' file; do
            candidates+=("$file")
        done < <("$git_cmd" -C "$repo_root" show --pretty= --name-only --diff-filter=ACMR -z HEAD)
    fi
fi

files=()
py_files=()
spell_files=()
for file in "${candidates[@]}"; do
    case "$file" in
        src/external/*|build*/*) continue ;;
    esac
    [ -f "${repo_root}/${file}" ] || continue
    case "$file" in
        *.c|*.cc|*.cpp|*.cxx|*.h|*.hh|*.hpp|*.hxx) files+=("$file") ;;
        *.py) py_files+=("$file") ;;
    esac
    case "$file" in
        *.py|*.md|*.txt|*.sh|*.yml|*.cpp|*.c|*.hpp|*.h|*.cc|*.cxx|*.hh|*.hxx)
            spell_files+=("$file")
            ;;
        *) ;;
    esac
done

if command -v codespell >/dev/null 2>&1; then
    "$git_cmd" -C "$repo_root" log -1 --format=%B > "${tmp_dir}/commit-message.txt"
    spell_targets=("${tmp_dir}/commit-message.txt")
    for file in "${spell_files[@]}"; do
        spell_targets+=("${repo_root}/${file}")
    done
    if ! codespell --ignore-words-list thirdparty,Ned,fave "${spell_targets[@]}"; then
        echo "error: codespell found issues" >&2
        exit 1
    fi
fi

if [ ${#files[@]} -eq 0 ] && [ ${#py_files[@]} -eq 0 ]; then
    echo "No source files to format."
    exit 0
fi

if [ ${#files[@]} -gt 0 ]; then
    echo "Formatting ${#files[@]} C/C++ file(s) with uncrustify:"
    printf '  %s\n' "${files[@]}"
    if ! "$uncrustify" -c "$config" --no-backup -q "${files[@]/#/${repo_root}/}"; then
        echo "error: uncrustify failed; rerunning without -q for diagnostics" >&2
        "$uncrustify" -c "$config" --no-backup "${files[@]/#/${repo_root}/}"
        exit 1
    fi
fi


# Format Python with black.

black_cmd=()
if command -v black >/dev/null 2>&1; then
    black_cmd=(black)
elif python3 -m black --version >/dev/null 2>&1; then
    black_cmd=(python3 -m black)
else
    echo "warning: black not found" >&2
fi

if [[ ${#py_files[@]} -gt 0 && ${#black_cmd[@]} -gt 0 ]]; then
    echo "Formatting ${#py_files[@]} Python file(s) with black:"
    printf '  %s\n' "${py_files[@]}"
    "${black_cmd[@]}" --line-length 120 --skip-string-normalization --target-version py312 \
        "${py_files[@]/#/${repo_root}/}"
fi
