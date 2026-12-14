-- --emit wasm: schedules run as often as they're due, not once each, and
-- @on_start comes after the top level
var log = []
var ticks = 0
@on_start fn boot() { log.push("start") }
@every(10ms) fn tick() { ticks += 1 }
@once @every(5ms) fn one_shot() { log.push("once") }
@delayed(150ms) fn check() {
    if ticks < 3 or log != ["main", "start", "once"] { exit(2) }
    exit(0)
}
log.push("main")
println("emit_wasm_schedules: ok")
