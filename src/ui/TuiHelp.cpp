#include "ui/TuiWorkspace.hpp"

namespace m1tmc {

using std::string;
using std::vector;

vector<string> TuiWorkspace::help_lines() const {
    vector<string> lines{
        "Esc cancels active input; otherwise it goes back.",
        "? closes help. q or Ctrl+D quits; Ctrl+C stops the proxy.",
        "Mouse: click rows; wheel scrolls; drag pane borders. Ctrl+L: layout/colors.",
        "{ / } scroll details without changing the selected packet or field.",
        ""
    };
    if (mutations.visible) {
        lines.insert(lines.end(), {
            "Mutation previews",
            "g: recipe; field slotId 0,1,8,9 or bytes 16 0 [offset].",
            "j/k: cases. [ ]: details. u: read-only candidate bytes.",
            "d: copy a valid case to an unsent draft. F2 opens drafts.",
            "w: save JSON. S: save script. These actions send nothing.",
            "r: run <first> <last> <delay ms> [response ms]; Enter starts.",
            "x: stop future cases. Leaving this view also stops future cases.",
            "One queued case at a time. Written means socket write, not acceptance.",
            "v: server observations. j/k: response packet. u: read-only bytes.",
            "E: save current run evidence; existing files are never overwritten.",
            "t: edit timing without sending. p/l: save/load recipe and timing.",
            "Loading settings clears the preview. g generates again; r starts.",
            "F9: saved settings, runs and comparisons; independent of live sessions.",
            "Response windows follow writes; timing does not prove causation.",
            "Rejected cases are skipped; validators do not prove acceptance."
        });
    } else if (inspector.visible) {
        lines.insert(lines.end(), {
            "Byte inspector",
            "Arrows/hjkl: move. +/-: length. f: byte/field selection.",
            "Highlighted hex digits and ASCII cells identify the selected bytes.",
            "n/p: overlapping fields. 0/$: start/end. PgUp/PgDn: page.",
            "[xx]: full bytes. {xx}: shared packed bits; Masks shows ownership.",
            "i: numeric candidates. t: candidate endian, not protocol endian.",
            "Drafts only: e edits selection; c compares at the same offsets.",
            "Enter/Ctrl+S: apply locally. Ctrl+U: clear. Ctrl+R: restore.",
            "Field edits preserve neighboring bits. Raw edits may change length.",
            "u returns to the source view. Esc returns to packets."
        });
    } else {
        switch (page) {
            case Page::Packets:
                lines.insert(lines.end(), {
                    "Packets: 1 Live, 2 Hidden types, 3 Watchlist, 4 Catalog.",
                    "Catalog: / searches names/hex IDs; s phase; d direction; a clear.",
                    "Catalog: p selects a protocol; P follows the session protocol.",
                    "Catalog: n copies a retained example; t makes a supported template.",
                    "Templates contain zero placeholders; review them before sending.",
                    "Catalog has all bundled Play names and a core subset of other phases.",
                    "Hidden lists type rules, not hidden traffic; r restores, c restores all.",
                    "w watches a selected packet type; W edits the watchlist IDs.",
                    "Watchlist: Enter opens the selected type's traffic; Esc returns.",
                    "Watched traffic ignores Live filters and hidden types.",
                    "Type rules are shared across sessions, use Play IDs, and are not saved.",
                    "Arrows/j/k pause this view on a packet. Space follows live again.",
                    "Pausing the view does not pause forwarding or file capture.",
                    "b: pin/unpin this packet. B: pinned packets / all packets.",
                    "Pins keep bytes in memory, ignore hidden types, and expire with the session.",
                    "Tab: next active connection. [ ]: details. u: inspect bytes.",
                    "n: new local draft in Repeater. Creating a draft sends nothing.",
                    "Ctrl+F: display-filter controls, also available by mouse.",
                    "/: name contains. f: packet ID. d: direction. o: source.",
                    "z: size min:max. h: hide from Live. x: edit hidden type IDs.",
                    "Example exclusions: s2c:0x26,c2s:0x1b; bare IDs hide both ways.",
                    "Blank input clears one filter; a clears all. Filters combine.",
                    "Filters change this list only; traffic and capture continue.",
                    "Pins survive history eviction; use file capture to save traffic to disk.",
                    "c2s: client to server. s2c: server to client. *: injected packet.",
                    "Encryption shows the connection state; Sending shows availability.",
                    "Outside Catalog: v/t/S/E/F open Repeater/Intercept/Scripts/Entities/Server."
                });
                break;
            case Page::Repeater:
                lines.insert(lines.end(), {
                    "Repeater: edit a local snapshot, then explicitly send it once.",
                    "s then Enter: send once. Editing and resetting send nothing.",
                    "F1 Packets, select a packet, then n creates a draft here.",
                    "Arrows/j/k: draft. [ ]: details. u: inspect or edit bytes.",
                    "E: choose a field, Enter, edit its value. e: hex. J: NBT/text or JSON.",
                    "Nested examples: location.x=-1, flags.onGround=true.",
                    "Strings use JSON quotes. Typed edits preserve the field layout.",
                    "Documents: arrows/Home/End/Delete; Enter newline; Ctrl+S apply.",
                    "Ctrl+U clears; Ctrl+R restores. Esc cancels document edits.",
                    "c: compare. r: reset. x: delete. M: mutation previews.",
                    "[original] matches source bytes; [edited] has local payload changes.",
                    "Queued/written reports transport progress, not Minecraft acceptance.",
                    "Drafts expire with their session. F1 then n creates another."
                });
                break;
            case Page::Intercept:
                lines.insert(lines.end(), {
                    "One-shot interception",
                    "a: rule, e.g. c2s 0x34 30000. Timeout is ms (default 5000).",
                    "Enter arms. Matching uses the original outgoing packet.",
                    "f/d: forward/drop held head, then Enter to confirm.",
                    "e/E: hex/field edit. c: compare. r: reset. u: inspect bytes.",
                    "Saving an edit stays local; f then Enter forwards edited bytes.",
                    "x then Enter disables and releases original buffered traffic.",
                    "A hold blocks its direction, including later nonmatching packets.",
                    "Timeout/overflow/disable forwards originals and discards edits.",
                    "Esc changes the UI only; an armed rule or hold remains active."
                });
                break;
            case Page::Scripts:
                lines.insert(lines.end(), {
                    "Saved scripts",
                    "First line: protocol <number>. Older scripts default to 772.",
                    "n: new. e: edit. f: files. Enter: load. t: execution trace.",
                    "Files: click selects; double-click opens without running.",
                    "Editor: click places the blinking caret; Shift+drag selects code.",
                    "Ctrl+E: finish editing. Ctrl+S/s: save. v: validate.",
                    "r: run the saved buffer on the selected session; it may send packets.",
                    "x: stop future script steps. The runner is shared across sessions.",
                    "Tab: next active connection. d: discard unsaved changes (confirm).",
                    "Esc leaves editing; a second Esc returns to packets.",
                    "The unsaved buffer is retained. Leaving the tab does not stop a run.",
                    "Save and validate do not execute; r is the explicit run action."
                });
                break;
            case Page::Entities:
                lines.insert(lines.end(), {
                    "Entity research",
                    "Enter: timeline, then original packet. u: bytes. n: draft.",
                    "/: type/name/UUID/exact numeric ID; type:zombie filters a type.",
                    "Type names use this session's protocol registry; unknown IDs stay numeric.",
                    "XYZ is last observed, with server/client source and packet sequence.",
                    "Relative moves need an absolute baseline; unreadable moves mark it stale.",
                    "XYZ describes original traffic; edits and client interpolation may differ.",
                    "m: observed health, equipment, effects and metadata; m returns to identity/XYZ.",
                    "Food/saturation come from your player's vitals packet, when observed.",
                    "r: save a local alias; Ctrl+U then Enter clears it. Esc cancels.",
                    "Aliases match configured upstream host + port + observed UUID across joins.",
                    "Local aliases do not rename packets, server names, or saved observations.",
                    "Unobserved slots stay unknown; empty means an explicit empty-item update.",
                    "Effect durations are values at receipt, not a live expiry prediction.",
                    "Timeline summaries describe that event; lifetime details show latest values.",
                    "Removed/reused IDs and world resets close lifetimes; no identity is carried over.",
                    "a: open/all lifetimes. x: clear. [ ]: lifetime. { }: details.",
                    "b: previous entity view. Tab: active connection. Space: live/pause.",
                    "Identity comes from received originals; injected sends are excluded."
                });
                break;
            case Page::Server:
                lines.insert(lines.end(), {
                    "Passive server research",
                    "No probes are sent. Evidence stays scoped to its source session.",
                    "1: all findings. 2: observed traffic. 3: server claims.",
                    "4: inferences. 5: conflicts. Category and text filters combine.",
                    "Observed means received bytes; claims are server self-reports.",
                    "Inferences are candidates: low is a weak hint, medium a stronger hint.",
                    "Neither confidence level verifies installation or gives a probability.",
                    "Enter: supporting evidence, then original reply. r: request bytes.",
                    "u: byte inspector. b: previous view. [ ]: details. /: filter.",
                    "Tab: retained connection, or before/after during comparison.",
                    "e: all evidence. a: all sessions. Space: live/pause.",
                    "s: export scope. o: open saved. c: compare. l: live data.",
                    "Export/compare use all evidence in the session scope, regardless of filters.",
                    "Recorded connections include closed observations; live packet tools stay separate.",
                    "Confidence measures inference; a channel alone does not prove a plugin.",
                    "Not observed in a sample does not prove absence or removal."
                });
                break;
            case Page::Campaigns:
                lines.insert(lines.end(), {
                    "Saved campaigns",
                    "Enter: open file. o: open path. D: directory. l/r: list files.",
                    "Files: click selects; double-click opens the saved result.",
                    "b: pin the opened run as baseline; open another, then c compares.",
                    "c again: return to cases. v: responses. u: read-only bytes.",
                    "j/k: select or scroll. [ ]: details. Settings are inspectable here.",
                    "Pending, queued and unconfirmed cases keep their saved status.",
                    "Different candidates or timing are flagged; causation is unverified.",
                    "Opening or comparing saved files cannot send packets."
                });
                break;
            case Page::Logs:
                lines.insert(lines.end(), {
                    "Application-wide proxy logs; includes all sessions.",
                    "Up/k: older lines. Down/j: newer. PgUp/PgDn: page.",
                    "Space: live/pause. g or Esc: packets.",
                    "Pausing freezes this view; logging and forwarding continue.",
                    "The buffer keeps 256 completed lines, up to 512 characters each."
                });
                break;
            case Page::Status:
                lines.insert(lines.end(), {
                    "Session and capture status",
                    "Current session, crypto/compression, filters, retention and capture.",
                    "Tab: next active connection. Arrows or PgUp/PgDn: scroll.",
                    "No packets are sent by opening this screen."
                });
                break;
        }
    }
    lines.insert(lines.end(), {
        "",
        "Ctrl+L: layout controls, reset pane sizes, and toggle packet-family colors.",
        "Release a divider to save this view's width or height proportion.",
        "Esc, keys, workspace switches and terminal resize cancel an active drag.",
        "NO_COLOR disables packet-family colors; names and directions remain explicit."
    });
    return lines;
}

}
