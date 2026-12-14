#!/bin/bash
# Opens real gfx windows through this platform's backend and checks what
# they showed and what input reached them. On Linux it starts its own
# Xvfb, so nothing appears on anyone's desktop. On Windows and macOS the
# windows are real ones, so there it only runs in CI.
set -u
cd "$(dirname "$0")/.."
XS=./xs
[ -x ./xs.exe ] && XS=./xs.exe

case "$(uname -s)" in
    Linux)
        want=x11
        if ! command -v Xvfb >/dev/null; then echo "skip: no Xvfb"; exit 0; fi
        unset WAYLAND_DISPLAY
        for n in $(seq 90 120); do [ -e /tmp/.X11-unix/X$n ] || break; done
        Xvfb :$n -screen 0 640x480x24 -nolisten tcp >/dev/null 2>&1 &
        xvfb=$!
        trap 'kill $xvfb 2>/dev/null' EXIT
        for _ in $(seq 50); do [ -e /tmp/.X11-unix/X$n ] && break; sleep 0.1; done
        export DISPLAY=:$n
        ;;
    Darwin) want=cocoa ;;
    MINGW*|MSYS*|CYGWIN*) want=win32 ;;
    *) echo "skip: no window backend here"; exit 0 ;;
esac
if [ "$want" != x11 ] && [ -z "${CI:-}" ]; then
    echo "skip: would open windows on this desktop (runs in CI)"
    exit 0
fi

tmp=$(mktemp -d)
# xs.exe on Windows needs a path it can open, not an MSYS one
command -v cygpath >/dev/null && tmp=$(cygpath -m "$tmp")
trap 'kill ${xvfb:-} 2>/dev/null; rm -rf "$tmp"' EXIT
pass=0
fail=0
check() {
    if [ "$2" = "$3" ]; then pass=$((pass + 1)); echo "  ok    $1"
    else fail=$((fail + 1)); echo "  FAIL  $1"; echo "        want: $3"; echo "        got:  $2"; fi
}

# a window shows what was drawn, and closes after XS_GFX_FRAMES frames
cat > "$tmp/draw.xs" <<'EOF'
import gfx
println(gfx.backend())
let win = gfx.window(64, 48, "xs gfx test", 3)
while win.open() {
    win.clear(gfx.rgb(10, 20, 30))
    win.rect(8, 8, 16, 16, gfx.RED)
    win.circle(48, 24, 6, gfx.YELLOW)
    win.present()
}
println(win.frames())
EOF
for backend in --vm --interp; do
    out=$(XS_GFX_FRAMES=10 XS_GFX_SHOT="$tmp/shot.png" "$XS" $backend "$tmp/draw.xs" 2>&1 | tr -d '\r')
    check "window on $want ($backend)" "$out" "$want
10"
done
cat > "$tmp/look.xs" <<EOF
import gfx
let s = gfx.load("$tmp/shot.png")
println(s.width(), s.height(), s.get(12, 12) == gfx.RED, s.get(48, 24) == gfx.YELLOW, s.get(2, 40) == gfx.rgb(10, 20, 30))
EOF
check "last frame saved" "$("$XS" "$tmp/look.xs" 2>&1 | tr -d '\r')" "64 48 true true true"

# a window that can't open says so
if [ "$want" = x11 ]; then
    out=$(DISPLAY= "$XS" -e 'import gfx
try { gfx.window(8, 8) } catch e { println(e.kind) }' 2>&1)
    check "no display is a GfxError" "$out" "GfxError"
fi

# input, where something can send it without a desktop: X11 under Xvfb
if [ "$want" = x11 ] && command -v xdotool >/dev/null; then
    cat > "$tmp/input.xs" <<'EOF'
import gfx
let win = gfx.window(64, 48, "xs gfx input", 2)
var held = false
while win.open() {
    for ev in win.events() {
        if ev.kind == "key_down" { println("down", ev.key) }
        if ev.kind == "text" { println("text", ev.text) }
        if ev.kind == "mouse_down" { println("click", ev.x, ev.y, ev.button) }
        if ev.kind == "wheel" { println("wheel", ev.dy) }
        if ev.kind == "key_down" and ev.key == "escape" { win.close() }
    }
    if win.key_down("left") { held = true }
    win.present()
}
println("held", held)
EOF
    "$XS" "$tmp/input.xs" > "$tmp/input.out" 2>&1 &
    prog=$!
    wid=""
    for _ in $(seq 50); do
        wid=$(xdotool search --name "xs gfx input" 2>/dev/null | head -1)
        [ -n "$wid" ] && break
        sleep 0.1
    done
    if [ -n "$wid" ]; then
        xdotool mousemove --window "$wid" 41 21
        sleep 0.3
        xdotool keydown Left; sleep 0.3; xdotool keyup Left
        xdotool key shift+q
        xdotool click 1
        xdotool click 4
        sleep 0.3
        xdotool key Escape
    fi
    wait $prog
    check "input reaches the window" "$(cat "$tmp/input.out")" "down left
down shift
down q
text Q
click 20 10 1
wheel 1.0
down escape
held true"
fi

echo "gfx windows: $pass passed, $fail failed"
[ $fail -eq 0 ]
