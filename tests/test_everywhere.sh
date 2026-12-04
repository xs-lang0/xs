#!/bin/bash
# test_everywhere.sh - `xs build --everywhere` and the `--` separator.
# Builds with only this machine's xs as runtime, so it runs offline.
cd "$(dirname "$0")/.."
pass=0
fail=0

ok()  { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "  FAIL  $1"; }

T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
export HOME="$T/home" USERPROFILE="$T/home"
mkdir -p "$HOME" "$T/proj/app/lib" "$T/proj/shared"

cat > "$T/proj/app/main.xs" <<'EOF'
use "./lib/outer.xs"
use "../shared/util.xs"
import os

println(outer.greet("world"))
println("twice {util.twice(21)}")
println("args {os.args}")
let name = input("")
println("hi {name}")
if len(os.args) > 0 and os.args[0] == "fail" { exit(3) }
EOF
cat > "$T/proj/app/lib/outer.xs" <<'EOF'
use "./inner.xs"
fn greet(who) { return inner.word() + ", " + who }
export { greet }
EOF
cat > "$T/proj/app/lib/inner.xs" <<'EOF'
fn word() { return "hello" }
export { word }
EOF
cat > "$T/proj/shared/util.xs" <<'EOF'
fn twice(n) { return n * 2 }
export { twice }
EOF

XS="$PWD/xs"
[ -x "$XS" ] || XS="$PWD/xs.exe"

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) run_app() { "$T/app.exe" "$@"; } ;;
    *)                    run_app() { sh "$T/app.exe" "$@"; } ;;
esac

if (cd "$T/proj/app" && "$XS" build --everywhere main.xs -o "$T/app.exe" --offline) > "$T/build.txt" 2>&1; then
    ok
else
    bad "build --everywhere failed: $(head -3 "$T/build.txt")"
fi
grep -q "4 files" "$T/build.txt" && ok || bad "bundle should hold 4 files: $(head -1 "$T/build.txt")"

head -c 6 "$T/app.exe" | grep -q "^MZxs='" && ok || bad "file should start with the MZ / sh header"
grep -aq '</noembed>' "$T/app.exe" && ok || bad "file should carry the web page"
tail -c 120 "$T/app.exe" | grep -aq '<!--xs-app id=' && ok || bad "file should end with the app marker"

out=$(echo bob | run_app a "b c" --help 2>/dev/null | tr -d '\r')
expect="hello, world
twice 42
args [a, b c, --help]
hi bob"
[ "$out" = "$expect" ] && ok || bad "first run printed: $out"

out=$(echo amy | run_app 2>&1 | tr -d '\r')
echo "$out" | grep -q "hi amy" && ok || bad "second run (unpacked copy) printed: $out"

echo x | run_app fail > /dev/null 2>&1
rc=$?
[ $rc -eq 3 ] && ok || bad "exit code should pass through, got $rc"

ls "$HOME/.xs/run"/*/src/app/lib/inner.xs > /dev/null 2>&1 && ok || bad "app should unpack under ~/.xs/run"

# `--`: everything after it belongs to the script
printf 'import os\nprintln(os.args)\n' > "$T/args.xs"
out=$("$XS" -- "$T/args.xs" --help --vm x 2>&1 | tr -d '\r')
[ "$out" = "[--help, --vm, x]" ] && ok || bad "xs -- file args printed: $out"

# a broken program never makes it into a file
printf 'let x =\n' > "$T/broken.xs"
if "$XS" build --everywhere "$T/broken.xs" -o "$T/broken.exe" --offline > /dev/null 2>&1; then
    bad "build of a file that doesn't parse should fail"
else
    ok
fi
[ ! -e "$T/broken.exe" ] && ok || bad "no output for a broken program"

# --include: data files come along and the app starts where they are
mkdir -p "$T/game/assets/maps" "$T/elsewhere"
printf 'first map\n' > "$T/game/assets/maps/one.txt"
printf 'left behind\n' > "$T/game/notes.txt"
cat > "$T/game/main.xs" <<'EOF'
import fs
import os
println(fs.read("assets/maps/one.txt").trim())
println(fs.exists("notes.txt"))
println(os.env("XS_APP_CWD"))
EOF
if (cd "$T/game" && "$XS" build --everywhere main.xs --include assets -o game.exe --offline) > "$T/build2.txt" 2>&1; then
    ok
else
    bad "build with --include failed: $(head -3 "$T/build2.txt")"
fi
grep -q "2 files" "$T/build2.txt" && ok || bad "main.xs plus one map expected: $(head -1 "$T/build2.txt")"
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) run_game() { "$T/game/game.exe"; } ;;
    *)                    run_game() { sh "$T/game/game.exe"; } ;;
esac
out=$(cd "$T/elsewhere" && run_game 2>&1 | tr -d '\r')
first=$(echo "$out" | sed -n 1p)
[ "$first" = "first map" ] && ok || bad "included file not found from another folder: $out"
[ "$(echo "$out" | sed -n 2p)" = "false" ] && ok || bad "files not asked for were packed: $out"
echo "$out" | sed -n 3p | grep -q "elsewhere" && ok || bad "XS_APP_CWD should name the caller's folder: $out"

# rebuilding over the output with the whole folder included doesn't pack the old output
if (cd "$T/game" && "$XS" build --everywhere main.xs --include . -o game.exe --offline) > "$T/build3.txt" 2>&1; then
    grep -q "3 files" "$T/build3.txt" && ok || bad "--include . should skip game.exe: $(head -1 "$T/build3.txt")"
else
    bad "build with --include . failed: $(head -3 "$T/build3.txt")"
fi

if "$XS" build "$T/args.xs" --include "$T/game" > /dev/null 2>&1; then
    bad "--include without --everywhere should be refused"
else
    ok
fi

echo ""
echo "  everywhere: $pass passed, $fail failed"
[ $fail -eq 0 ]
