# Writing .m1t scripts

Open **F6 Scripts** to write a program. Loading, editing and checking source do not run it. Choose Run to execute it. A calculation can run locally without a Minecraft connection or JavaScript.

```text
function clamp(value: number, minimum: number, maximum: number) -> number
    if value < minimum
        return minimum
    end
    if value > maximum
        return maximum
    end
    return value
end

let values = [12, 48, 23, 71]
let total = 0
for each value in values
    total = total + clamp(value, 0, 40)
end
show total
```

This shows `115`. Write one statement per line. An object in a declaration, assignment or show statement can span lines. Blank lines and indentation are optional. Close each block with `end`. Names are case sensitive. Use 1 to 32 ASCII letters, digits or underscores and start with a letter or underscore.

## Statements

In this grammar, square brackets indicate optional syntax and `...` indicates repetition. Write each header, statement and closing word on its own line.

```text
protocol version
budget steps
input name type

function name([parameter: type, ...]) -> type
    statements
    return expression
end

let name[: type] = expression
name = expression
show expression [as type]

if boolean-expression
    statements
[else
    statements]
end

for each item[: type] in list-expression [limit count]
    statements
end

while boolean-expression [limit count]
    statements
end
```

- Put optional headers and functions before executable commands. An `input` is a read-only value supplied by the caller when starting the program. A declaration does not save a binding. End a local calculation with `show` to see its result.
- `let` creates a binding. Omit the type to infer it. For dynamic reads the runtime checks the value. Assignment updates the nearest visible variable and preserves its type. A block can shadow an outer variable. Each branch and loop iteration has its own locals. Put a declaration before the block if later statements need its value.
- Functions take up to 16 typed arguments by value and must return the declared type on every path. They can update their parameters and locals, use control flow and call earlier functions. They cannot capture outer state, recurse, perform packet operations, read live entities or start JavaScript. Pass an observed value as an argument.
- Conditions require booleans. A `for each` loop takes a copy of the input list and checks the length and any item type before the body runs. `index(item)` starts at zero. `break` exits the innermost loop and `continue` advances it. The default ceiling is 16 iterations. An oversized list or a condition still true at the ceiling fails the run. Use an explicit limit and a sufficient step budget for longer loops.
- `show` retains a bounded preview per source line. Repeated visits replace that line's preview. Trailing observations are evaluated at completion. An unavailable trailing value carries its own diagnostic. Use a typed assignment before further actions when a value is required.

## Running a program

Use `m1tmc script-check file.m1t` to validate source without enabling it. For local calculations and timers, run `m1tmc script-run file.m1t [inputs.json]`. The optional file contains one JSON object with exactly the declared input names and types. For example, `{"amount":3}` supplies `input amount number`. An input file cannot select a session or authorize an operation.

To start a live program with the connection, add `--program file.m1t --session 1` and optionally `--inputs inputs.json` to the normal connection command. For example, this listens for a local client connecting to an offline-mode server.

```text
m1tmc --mode offline-intercept --program counter.m1t --session 1 127.0.0.1 auto localhost:25565
```

The number selects a connection in this process. The program waits for the selected session in its required protocol state. The CLI reports status while active. Ctrl+C stops the process, including the connection. A finished live program leaves the connection running.

In **F6 Scripts**, select a compatible connection for live work, create a script and paste the complete program. Choose **Save and run** or save first and choose **Run**. If prompted, paste the input object and press Enter. Inspect status and the trace in Scripts. **Stop** cancels future work. The Scripts workspace runs one program at a time. Opening, checking or saving a program never subscribes it to events.

## Event programs

Put optional headers, inputs and functions first, followed by shared state and one or more handlers. Put all executable commands inside the handlers. This program counts original Play packets by direction and reports the counts every five seconds.

```text
state received = 0
state sent = 0

on packet clientbound
    received = received + 1
end

on packet serverbound
    sent = sent + 1
end

every 5s
    show {
        received: received,
        sent: sent
    }
    received = 0
    sent = 0
end
```

Each event header takes the optional clauses below in the order shown. Use a positive integer followed by `ms`, `s` or `m` for a duration up to 24 hours.

```text
state name[: type] = expression

on packet direction [id decimal-id] [in protocol-state] [field "path=value"] [options]
on entity position [target expression] [options]
on region region-json [target expression] [options]
every duration [options]

options = [as name] [policy queue|skip|latest] [limit count] [cooldown duration] [when boolean-expression]
```

Follow each header with a nonempty body and `end`. The read-only event value is named `event` unless renamed with `as`. A target expression can use inputs and shared state. The `when` expression can also use the event. A false filter consumes no invocation or cooldown. Handlers support the same functions, typed JavaScript calls, local variables, branches and bounded loops as ordinary programs.

- Packet directions are `clientbound` or `s2c`, `serverbound` or `c2s` and `any`. Omit the ID to match all IDs in that direction. Only original received observations qualify. Injection, replay and delivery feedback do not trigger handlers. The event exposes packet data including `id`, `name`, `payload`, `decodeStatus` and available `fields`. A field condition requires a matching decoded value. Unknown packets can still be inspected as bytes.
- The default protocol state is `play`. Packet handlers also accept `handshake`, `status`, `login` and `configuration`. All handlers in one program share one protocol state. Sending, awaiting later packets and setting network delay require an eligible Play connection. The triggering packet continues normal processing. Keep inline interception and replacement rules separate.
- A timer first fires one interval after enablement. Its value has `event` equal to `"timer"`, a one-based `tick` and `intervalMs`. The monotonic schedule advances independently of invocation duration. Missed periods count as dropped and do not produce a burst of catch-up work. Timers without live dependencies can run locally.
- Entity position events include `entity` (a live reference), `position` and observation metadata. Region events use a JSON object with the five keys in the example below. Bounds include the minimum and exclude the maximum. For `enter` and `leave`, the first position for a lifetime establishes membership. A crossing includes `previousPosition`. Use `localPlayer` to restrict these to the observed local player. For `block_change`, `block_interact` or `block_dig`, use integer bounds, `localPlayer` set to false and no entity target. Interact and dig report client attempts. They do not prove a block changed.

```text
on packet serverbound id 52 field "slotId=2" as slot policy queue limit 3 cooldown 500ms
    show slot.fields
end

on region {"event":"enter","dimension":"overworld","minimum":[0,0,0],"maximum":[5,5,5],"localPlayer":false} target 42
    show event.position
end

on entity position target select_entity("id:42") as move policy latest
    show entity_state(move.entity)
end
```

Omit `target` to accept all qualifying entities. A numeric ID follows that ID, including later reuse. A live reference belongs to one lifetime. A query or `persistent_entity("example.org", 25565, "12345678-1234-1234-1234-123456789abc")` resolves when a candidate is processed. A UUID must match the connected server. Unavailable and ambiguous selectors filter the candidate and report the reason. A stale live reference fails execution. Use `entity_state` to take an immutable snapshot. Snapshots cannot serve as live targets.

### State, order and overload

- State initializes once in declaration order on each enable. A successful invocation commits its changes together. Later invocations see that commit. Local variables, call outputs, loop bindings, matched packets and packet templates belong to one invocation. A final `show` can report a missing value without failing the invocation. Use an assignment when the value is required.
- Invocations run serially within one instance. Waits and JavaScript calls keep that instance busy. Separate runners have independent schedules. Packet candidates are considered in declaration order, followed by position changes derived from the same observation. Field conditions, target resolution and `when` run at dispatch. A queued candidate can therefore be skipped or dropped before those checks.
- `queue` is the default. It runs pending candidates in arrival order. The program holds at most 64 pending candidates, with at most 64 KiB of packet payload each. Overflow drops the incoming candidate. `skip` skips candidates when the program is running an invocation or has pending work. `latest` replaces that handler's waiting candidate and appends the replacement at its new arrival time. It never interrupts the running invocation.
- A positive `limit` counts started invocations per handler. Omit it for continuous listening. Cooldown compares candidate arrival times with the last accepted arrival for that handler. Status distinguishes invoked, pending, skipped, cooldown, filtered and dropped counts. Replaced, oversized and discarded pending events count as dropped. The program completes when every handler reaches its limit.
- Each invocation has its own execution, wait and send budgets. Live inputs and state share the retained value budget. Region tracking keeps at most 4096 entity positions. Observation loss that invalidates state, a required stale target, a failed command or a timeout ends the run. Stop, disconnection or a change of binding or protocol generation ends the instance and discards pending work. Already received Handshake and Login observations may finish in their immediate successor state on the same connection. No later generation can use them. Unfinished changes do not commit. Queued packets and completed side effects cannot be recalled. Re-enabling starts with fresh state. No state is saved to disk.

## Values and expressions

The native types are `number`, `boolean`, `string`, `bytes`, `list` and `object`. Use `true`, `false`, double-quoted strings with JSON escapes, `bytes("00ff")`, `[1, 2]` and `{name: "alex", "slot id": 3}`. Lists and objects can contain nested values including `null`. Access members with `record.name`, `record["slot id"]` or `records[i].name`. Missing keys and out-of-range indices produce diagnostics.

Operators bind in this order, strongest first. Binary operators at the same level associate to the left. Parentheses override precedence.

| Operators | Meaning |
| --- | --- |
| `()`, `.`, `[]` | Call, property and zero-based index |
| `+`, `-`, `not` | Unary sign and boolean negation |
| `*`, `/`, `%` | Product, division and integer remainder |
| `+`, `-` | Sum and difference |
| `<`, `<=`, `>`, `>=` | Numeric comparison |
| `==`, `!=` | Equality of numbers, strings or booleans |
| `and` | Boolean conjunction |
| `or` | Boolean disjunction |

Both operands are evaluated, including for `and` and `or`. Use an `if` block to guard a potentially invalid read.

Integer literals and integral arithmetic preserve values from −9223372036854775808 through 18446744073709551615. Use `integer("9007199254740993")` for canonical decimal integer text. Exact integer quotients remain integers. Fractional division and decimal arithmetic use finite floating point within ±9007199254740991. Overflow, division by zero and mixing a larger integer with a decimal fail. Use `to_string` to preserve a wide integer across a text boundary.

| Operation | Result |
| --- | --- |
| `to_number(text)`, `to_boolean(text)`, `to_string(value)` | Explicit conversions between text and numbers or booleans |
| `concat(a, b)`, `contains(text, part)` | Join strings or bytes, or test a substring |
| `range(5)` | The list `[0, 1, 2, 3, 4]`. Use a literal count from 0 to 1024 |
| `length(value)` | String byte count, byte count, list length or property count |
| `append(items, value)`, `put(data, key, value)` | A new list or object. Use an existing index to replace a list element |
| `lookup(data, key)`, `lookup_number(data, key)` | Read a member or require a particular type |
| `read_string(record, "/player/name")` | Read a typed JSON Pointer. Use any native type after `read_` or `lookup_` |
| `slice(data, offset, length)`, `replace(data, offset, length, bytes)` | Copy or replace a byte range |

Operations leave their arguments unchanged. Assign the result to keep an update. Bytes travel as arrays of integers from 0 to 255. Use `bytes(...)` and declared types at interfaces where an array of small integers could also represent a list.

## Packets and observations

The following example requests a send when run on an eligible protocol 772 connection. Packet IDs, available fields and encodings depend on the protocol and direction.

```text
protocol 772
packet slot c2s 52 0000
let next = 3
set-value slot slotId next
send slot
```

Use `c2s` for client to server and `s2c` for server to client. A payload is hexadecimal without framing or packet ID. Use `-` for an empty payload.

| Command | Effect when run |
| --- | --- |
| `packet name direction id payload` | Prepare a template |
| `set name path=literal`, `set-value name path expression` | Edit a template using a literal or a numeric expression |
| `send name`, `send direction id payload` | Request transmission through the connection writer |
| `wait milliseconds` | Wait 1 to 10000 ms |
| `await direction id timeout [path=value]` | Wait up to 1 to 10000 ms for a matching observation |
| `await-packet name direction id timeout [path=value]` | Bind the matched packet object for expressions |
| `capture name path`, `capture-packet name` | Read a numeric field or copy the matched packet into a template |
| `replace-next name timeout` | Arm a replacement with a prepared template |
| `network-delay c2s = expression, s2c = expression` | Set either or both directional delays in whole milliseconds from 0 to 10000 |

Where a packet object is available, use `integer(packet.exactFields.fieldName)` for a wide integer supplied as decimal text. Numeric capture retains its existing safe range. Queuing a send does not establish a socket write or server acceptance. Cancellation stops further work and cannot undo queued traffic.

An inline rule is a standalone operation. Use `intercept direction id timeout as name decision [continuous] [when condition]`. Choose `pass`, `drop` or `modify`. For `modify`, append `payload expression` or one or more `set "path" = expression` clauses. The bound packet is available to the rule. Rules accept a restricted set of native expressions, exclude protocol transitions and cannot call user functions or JavaScript. Both replacement forms take a timeout of 100 to 10000 ms.

## Entities

```text
let query = select_entity("id:42")
let target = resolve_entity(query)
let observed = entity_state(target)
show observed
```

A numeric ID alone can be reused. `select_entity(filter)` describes a current tracker query. `persistent_entity(host, port, uuid)` describes a UUID on one server. Neither selector stores a particular spawn. `resolve_entity` requires exactly one current observable match on the selected connection. No match or multiple matches produce an error. Tracking only exposes observed state.

A live reference binds the connection, protocol generation, world, ID and entity lifetime. `entity_state(reference)` checks that identity before reading. An old reference stays invalid after a despawn and ID reuse. The returned object is a snapshot. Later changes do not update it. To use a supplied reference, declare `input target object` and read `entity_state(target)`.

## Optional JavaScript

```text
let sample = 21
javascript scale (n: number = sample) -> (answer: number) using "x => ({answer: x.n * 2})"
show scale.answer
```

A call receives a named object and returns an object matching the declared output ports. Access results as `callName.port`. A single numeric result also supports the legacy call name. Calls run in isolation only when execution reaches them. Use a JavaScript-enabled build. Calls belong outside branches, loops and native functions. Each has up to 16 inputs, 1 to 16 outputs and a five-second timeout. Integers outside JavaScript's safe range must cross as text, including inside structured data.

## Bounds and compatibility

Validation checks syntax, names, types and conservative loop costs without executing a program. Dynamic values are checked again at use. Source errors include a line and expression syntax errors include a byte position. The default budget is 256 steps. Set `budget` up to 16384. Calls share the caller's budget. Source is limited to 64 KiB or 256 KiB with JavaScript. A program allows 256 source statements, eight nested control blocks, eight active calls, 1024 items per loop, 32 observations and 32 JavaScript calls. Expressions allow 16 levels and 128 evaluated nodes. Collections hold up to 1024 entries. Byte operations and packet templates are limited to 4096 bytes each. Retained inputs share 1 MiB. Scheduling limits include 64 sends or replacements and a 60-second allowance for waits, calls and send spacing, with a separate allowance for local JavaScript-only schedules.

Earlier scripts can still use `endif`, `endfor`, `endwhile`, `endrepeat`, numeric `let` updates, JSON-based typed commands, JavaScript definitions and interception rules. A legacy `repeat 3` block expands three copies before execution, up to 16 copies. It introduces no runtime loop for `break` or `continue`. Use `end` for new lexical blocks. Existing `event-packet` and `event-region` handlers receive a named observation from their host. `initialize name: type = expression` keeps an existing event value. Loading a handler does not subscribe it to events.
