-- skip-backend: xs.wasm (no threads: a task runs to its end where it's spawned)
-- exit() ends the program even with a task that never would

spawn { loop { pause 5ms } }
spawn { pause 10ms }
pause 20ms
println("exit with tasks: ok")
exit(0)
