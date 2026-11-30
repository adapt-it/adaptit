#!/bin/sh
set -eu

fixtures=$1
tmp=$(mktemp -d)
cleanup() {
    status=$?
    if [ "$status" -ne 0 ] && [ -n "${ADAPTIT_TEST_ARTIFACTS:-}" ]; then
        mkdir -p "$ADAPTIT_TEST_ARTIFACTS/conversion" &&
            cp -R "$tmp/." "$ADAPTIT_TEST_ARTIFACTS/conversion/" || true
    fi
    rm -rf "$tmp"
    exit "$status"
}
trap cleanup EXIT
unset DISPLAY WAYLAND_DISPLAY
export HOME="$tmp/home" XDG_CONFIG_HOME="$tmp/config"
mkdir "$HOME" "$XDG_CONFIG_HOME"

convert() {
    ./adaptit-cli convert --from usfm --to usfm --text source "$@"
}
compare_export() {
    if ! cmp "$1" "$2"; then
        if [ -n "${ADAPTIT_TEST_ARTIFACTS:-}" ]; then
            cp "$1" "$2.expected" || true
            diff -u "$1" "$2" > "$2.diff" || true
        fi
        return 1
    fi
}
check_conversion() {
    input=$1 expected=$2 name=$3
    convert "$input" "$tmp/$name.usfm"
    compare_export "$expected" "$tmp/$name.usfm"

    # Reopen only the XML in a new process, without a sidecar or project.
    ./adaptit-cli convert --from usfm --to xml "$input" "$tmp/$name.xml"
    mkdir "$tmp/reopen-$name"
    cp "$tmp/$name.xml" "$tmp/reopen-$name/document.xml"
    ./adaptit-cli convert --from xml --to usfm --text source \
        "$tmp/reopen-$name/document.xml" "$tmp/$name-reopened.usfm"
    compare_export "$expected" "$tmp/$name-reopened.usfm"
}
for fixture in minimal marker-boundaries; do
    check_conversion "$fixtures/$fixture.usfm" "$fixtures/$fixture.expected.usfm" "$fixture"
done

# The existing DocV5 fixture covers footnotes, cross-references, nested
# formatting, an unknown marker, and Unicode punctuation. Only the BOM is added.
check_conversion "$2" "$fixtures/docV5_additions_test3.expected.usfm" docV5

expect_failure() {
    code=$1 diagnostic=$2
    shift 2
    status=0
    "$@" 2>"$tmp/error" || status=$?
    if [ "$status" -ne "$code" ] || ! grep -F "$diagnostic" "$tmp/error" >/dev/null; then
        printf 'Expected exit %s and diagnostic "%s", got exit %s\n' "$code" "$diagnostic" "$status" >&2
        head -c 2000 "$tmp/error" >&2
        return 1
    fi
}
expect_failure 1 'could not read source USFM' convert "$tmp/missing.usfm" "$tmp/minimal.usfm"
printf '\\h Header only\n' > "$tmp/header.usfm"
expect_failure 1 'input must contain structured USFM' convert "$tmp/header.usfm" "$tmp/minimal.usfm"
cmp "$fixtures/minimal.expected.usfm" "$tmp/minimal.usfm"

expect_failure 2 'invalid or unsupported arguments' ./adaptit-cli convert --from usfm --to xhtml \
    "$fixtures/minimal.usfm" "$tmp/unsupported.xhtml"
test ! -e "$tmp/unsupported.xhtml"

printf '<OtherDocument/>\n' > "$tmp/not-adapt-it.xml"
printf '<?xml version="1.0"?><AdaptItDoc><Settings docVersion="10"/></AdaptItDoc>\n' > "$tmp/legacy.xml"
for input in "$tmp/not-adapt-it.xml" "$tmp/legacy.xml"; do
    expect_failure 1 'expected a native Adapt It XML document' \
        ./adaptit-cli convert --from xml --to usfm --text source "$input" "$tmp/minimal.usfm"
done
cmp "$fixtures/minimal.expected.usfm" "$tmp/minimal.usfm"

# Temp names must not extend the requested basename or change existing permissions.
long_output="$tmp/$(printf '%0251d' 0).sfm"
touch "$long_output"
chmod 640 "$long_output"
convert "$fixtures/minimal.usfm" "$long_output"
test "$(stat -c %a "$long_output")" = 640
cmp "$fixtures/minimal.expected.usfm" "$long_output"
./adaptit-cli convert --from usfm --to xml "$fixtures/minimal.usfm" "$long_output"
test "$(stat -c %a "$long_output")" = 640
cmp "$tmp/minimal.xml" "$long_output"
test -z "$(find "$HOME" "$XDG_CONFIG_HOME" -type f -print -quit)"
