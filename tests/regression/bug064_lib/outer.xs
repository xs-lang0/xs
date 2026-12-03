use "./inner.xs"

fn greet(who) { return inner.say(who) }
fn depth() { return inner.level + 1 }

export { greet, depth }
