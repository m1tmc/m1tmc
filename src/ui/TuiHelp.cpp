// SPDX-License-Identifier: MPL-2.0

#include "ui/TuiWorkspace.hpp"

#include <algorithm>

namespace m1tmc {

using std::string;
using std::vector;

vector<string> TuiWorkspace::help_lines() const {
    const auto reference = help_reference();

    if (help_section == 2) {
        return reference;
    }

    vector<string> lines;

    if (help_section == 0) {
        lines = {
            "Arrows select; Enter opens. Esc or ? returns to your workspace.",
            "Click selects; double-click opens. Wheel scrolls.",
            "Shift+Tab focuses actions; Tab cycles them; Enter activates.",
            "Right-click a row or Shift+F10 opens its Actions.",
            "",
            "Current workflow"
        };
    } else {
        lines = {"Current workflow", ""};
    }

    const size_t beginning = 0;
    size_t end = beginning;

    while (end < reference.size() && reference[end] != "Application navigation") {
        ++end;
    }

    const size_t count = help_section == 0 ? std::min(size_t{4}, end - beginning) : end - beginning;
    lines.insert(lines.end(), reference.begin() + beginning, reference.begin() + beginning + count);

    if (help_section == 0) {
        lines.push_back("");
        lines.push_back("2 Workflow: more controls | 3 Reference: shortcuts and technical details");
    }

    return lines;
}

vector<string> TuiWorkspace::help_reference() const {
    vector<string> lines;

    if (mutations.visible && !byte_inspector_visible()) {
        lines.insert(lines.end(), {
            "Packet experiments",
            "M in Repeater prepares an experiment from the current draft.",
            "1/2/3: field values, supported boundaries, or advanced raw bytes.",
            "Enter edits a setting. G generates variants without sending.",
            "N: configure variants. s: current case, all cases, or a contiguous range.",
            "r: execution settings, c: review, then Enter explicitly starts.",
            "Delay paces confirmed writes. Observation follows each confirmed write.",
            "x or leaving an owned active experiment stops future cases; queued writes may finish.",
            "Socket written does not mean Minecraft accepted the action.",
            "v: subsequent traffic. o: original bytes. u: candidate bytes. i: technical details.",
            "E: save results. F7: historical results and comparisons; read-only.",
            "Advanced: g recipe; t timing; R textual run; p/l save/load settings.",
            "d: copy a valid variant to an unsent draft. w: JSON. S: script export.",
            "Exports, edits, generation and loading settings do not execute.",
            "Preview limits: 64 cases, 4 KiB source/variant payload.",
            "Raw layout is partial or unknown decoding. Invalid cases remain inspectable.",
            "Recipes: field slotId 0,1,8,9; field x boundaries; bytes 16 0 [offset].",
            "Values may use JSON quotes, including commas within one text value.",
            "Settings and recipe errors retain your input. Arrows/Home/End edit values."
        });
    } else if (byte_inspector_visible()) {
        lines.insert(lines.end(), {
            "Byte inspector",
            "Arrows/hjkl: move. +/-: length. f: byte/field selection.",
            "Wheel or scrollbar: browse without changing the selected byte.",
            "Drag the pane divider to resize bytes and field details.",
            "Highlighted hex digits and ASCII cells identify the selected bytes.",
            "n/p: overlapping fields. 0/$: start/end. PgUp/PgDn: page.",
            "[xx]: full bytes. {xx}: shared packed bits; Masks shows ownership.",
            "i: numeric candidates. t: candidate endian, not protocol endian.",
            "Drafts/held packets: e edits bytes in the hex grid; c compares.",
            "Hex digits overwrite nibbles; arrows/click move the cursor.",
            "Insert toggles insertion; Delete removes selected bytes.",
            "Enter/Ctrl+S: apply locally. Esc cancels. Ctrl+R undoes unsaved edits.",
            "Hex paste must fit overwrite/range; Ctrl+U clears rejected paste.",
            "E: advanced range replacement. Field mode preserves packed bits.",
            "Field edits preserve neighboring bits. Raw edits may change length.",
            "u or Esc returns to the source view."
        });
    } else {
        switch (page) {
            case Page::Packets:
                lines.insert(lines.end(), {
                    "Arrows/j/k select a packet. Space follows live traffic again.",
                    "Pausing the view never pauses forwarding or file capture.",
                    "u: inspect bytes and fields. n: create an unsent Repeater draft.",
                    "Ctrl+F: display filters. /: name; f: ID; d: direction; o: source.",
                    "z: size min:max. Blank clears one filter; a clears all filters.",
                    "Filters combine and affect only this list, not traffic or capture.",
                    "c2s: client to server. s2c: server to client. *: injected packet.",
                    "Tab chooses another active connection when several are available.",
                    "b: pin/unpin this packet. B: pinned packets / all packets.",
                    "Pins survive history eviction, but expire with their connection.",
                    "F8: connection, retention and file capture status.",
                    "",
                    "Packet views: 1 Live, 2 Hidden types, 3 Watchlist, 4 Catalog.",
                    "h hides a Play type from Live. Hidden: r restores, c restores all.",
                    "x edits hidden IDs, e.g. s2c:0x26,c2s:0x1b; bare IDs hide both ways.",
                    "w watches a Play type; W edits the watchlist IDs.",
                    "Watchlist: Enter opens the type's traffic; Esc returns.",
                    "Watched traffic ignores Live filters and hidden types.",
                    "Type rules are shared across connections and are not saved.",
                    "",
                    "Catalog: / searches names/hex IDs; s state; d direction; a clear.",
                    "p selects a protocol; P follows the chosen connection's protocol.",
                    "n copies a retained example; t creates a supported unsent template.",
                    "Review template defaults before sending. Unknown layouts stay raw.",
                    "Catalog includes bundled Play names and a subset of other states."
                });
                break;
            case Page::Repeater:
                lines.insert(lines.end(), {
                    "Repeater: edit a local snapshot, then explicitly send it once.",
                    "s then Enter: review and send the draft once.",
                    "F1 Packets, select a packet, then n creates a draft here.",
                    "Arrows/j/k: draft. Enter: fields. [ ]: details. u: bytes.",
                    "E: choose a field, Enter, edit its value. e: hex. J: NBT/text or JSON.",
                    "Field values: enter text without quotes; choose true/false for booleans.",
                    "Documents: arrows/Home/End/Delete; Enter newline; Ctrl+S apply.",
                    "Ctrl+U clears; Ctrl+R restores. Esc cancels document edits.",
                    "c: compare. r: reset. x: delete. M: packet experiments.",
                    "[original] matches source bytes; [edited] has local payload changes.",
                    "Queued/written reports transport progress, not Minecraft acceptance.",
                    "Drafts expire with their session. F1 then n creates another."
                });
                break;
            case Page::Intercept:
                lines.insert(lines.end(), {
                    "One-shot interception",
                    "Arrows: prepare a Play packet target; selection never arms.",
                    "/: search name or hex ID. d: direction filter. C: clear filters.",
                    "Enter reviews the target; Enter again arms once. R: settings.",
                    "P: Hold selected packet only / Preserve packet order. H: duration.",
                    "Selected only lets later packets continue; release may arrive out of order.",
                    "R: settings. Existing manual rules default to preserving order.",
                    "a: manual rule, e.g. c2s 0x34 unlimited or c2s 0x34 5000.",
                    "Enter arms. Matching uses the original outgoing packet.",
                    "f/d: forward/drop held head, then Enter to confirm.",
                    "Held: arrows/click select fields; Enter edits the current value locally.",
                    "e/E: hex/manual expression. c: compare. r: reset. u: inspect bytes.",
                    "Saving an edit stays local; f then Enter forwards edited bytes.",
                    "x then Enter disables and releases original buffered traffic.",
                    "Preserve order buffers later packets in the held direction.",
                    "Timed expiry, overflow or disable forwards originals and discards edits.",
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
                    "Ctrl+E: finish editing. Ctrl+S: save and keep editing. v: validate.",
                    "Ctrl+G (or R outside editing): Save and run explicitly; Save alone never runs.",
                    "Syntax and readiness follow the current buffer and selected connection.",
                    "l: reload the file after saving/discarding edits. D in Files: remove (confirm).",
                    "g: jump to a current-buffer error. y: copy script or selected file.",
                    "r: run the saved buffer on the selected session; it may send packets.",
                    "x: stop future script steps. The runner is shared across sessions.",
                    "Tab: next active connection. d: discard unsaved changes (confirm).",
                    "Esc leaves editing; a second Esc returns to packets.",
                    "The unsaved buffer is retained. Leaving the tab does not stop a run.",
                    "Run feedback identifies the submitted snapshot even if the editor changes.",
                    "A running script must be stopped before starting another."
                });
                break;
            case Page::Entities:
                lines.insert(lines.end(), {
                    "Entity research",
                    "Enter: timeline, then original packet. u: bytes. n: draft.",
                    "Click/arrows select while observation stays live. Space pauses the view.",
                    "Nearest entities appear first; i/t/d choose ID, name or distance sorting.",
                    "/: alias/type/name/UUID/exact numeric ID; type:zombie filters a type.",
                    "Type names use this session's protocol registry; unknown IDs stay numeric.",
                    "XYZ is last observed, with server/client source and packet sequence.",
                    "Relative moves need an absolute baseline; unreadable moves mark it stale.",
                    "XYZ describes original traffic; edits and client interpolation may differ.",
                    "Overview groups contents, vitals, appearance, state, relationships and equipment.",
                    "Dropped items show the observed stack; unknown meanings retain raw values.",
                    "Variants use versioned definitions or received registry names; unknown IDs stay numeric.",
                    "m: Technical details with metadata indices/types, raw values and provenance.",
                    "Food/saturation come from your player's vitals packet, when observed.",
                    "r: save a local alias; Ctrl+U then Enter clears it. Esc cancels.",
                    "Aliases match configured upstream host + port + observed UUID across joins.",
                    "Local aliases do not rename packets, server names, or saved observations.",
                    "Unobserved slots stay unknown; empty means an explicit empty-item update.",
                    "Effect durations are values at receipt, not a live expiry prediction.",
                    "Timeline shows values at that event; Enter opens its original packet.",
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
                    "Enter expands groups, opens supporting evidence, then the original reply.",
                    "m: technical details. y: copy exact values and provenance. r: request bytes.",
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
                    "Saved experiment results",
                    "Enter: open file. o: open path. D: directory. l/r: list files.",
                    "Files: click previews; double-click opens. /: filename filter. x: clear filter.",
                    "Generated filenames show saved dates; i exposes exact filenames and identities.",
                    "Saved variants, settings, and execution results keep their distinct meanings.",
                    "b: pin the opened run as baseline; open another, then c compares.",
                    "1: cases. 2: subsequent traffic. 3: comparison. B clears the baseline.",
                    "c again: return to cases. v: responses. u: read-only bytes. y: copy details.",
                    "Esc returns through packet, case, and file views before leaving Runs.",
                    "j/k: select or scroll. [ ]: details. Settings are inspectable here.",
                    "Pending, queued and unconfirmed cases keep their saved status.",
                    "Different candidates or timing are flagged; causation is unverified.",
                    "Opening or comparing saved files cannot send packets."
                });
                break;
            case Page::Logs:
                lines.insert(lines.end(), {
                    "Application logs; includes all sessions.",
                    "Up/k: older lines. Down/j: newer. PgUp/PgDn: page.",
                    "Space: live/pause. [ ]: full selected line. g or Esc: packets.",
                    "Pausing freezes this view; logging and forwarding continue.",
                    "The buffer keeps 256 completed lines, up to 8 KiB each; truncation is marked.",
                    "1: all output. 2: warnings + errors. 3: errors. /: search. x: clear search.",
                    "y: copy selected message. Times are UTC at receipt by the log buffer.",
                    "Only explicit ERROR/WARN/INFO prefixes supply severity.",
                    "Packet volume is set in Settings > Logging; operational errors stay visible."
                });
                break;
            case Page::Status:
                lines.insert(lines.end(), {
                    "Session and capture status",
                    "Summary: listener, Minecraft phase, inspection and capture.",
                    "1: summary. 2 or d: technical details, retention and counters.",
                    "Traffic counts are bytes written to sockets in this connection, including injections.",
                    "Relay-only phases/compression show the last observation, not current state.",
                    "Tab: next active connection. Arrows or PgUp/PgDn: scroll.",
                    "No packets are sent by opening this screen."
                });
                break;
        }
    }

    lines.insert(lines.end(), {
        "",
        "Application navigation",
        "Mouse: click selects, wheel scrolls, drag borders resizes.",
        "Right-click a row or Shift+F10: Actions; Esc dismisses.",
        "Shift+Tab focuses actions; Tab cycles; Enter activates.",
        "Copy details requests OSC 52 clipboard support from the terminal.",
        "Copy: terminal selection/copy shortcut; Shift+drag in most terminals.",
        "Navigation: F1 Packets, F2 Repeater, F3 Intercept, F4 Entities, F5 Server,",
        "F6 Scripts, F7 Runs, F8 Status, F9 Logs. F10 Home; F11 Settings; F12 Stop.",
        "Tab changes the live connection only when a choice is needed.",
        "Paste into editors: use the terminal paste command (bracketed paste supported).",
        "Ctrl+C or Ctrl+D exits. F12 stops the proxy and returns Home.",
        "Outside editors, q stops to Home; without Home navigation, q exits.",
        "Ctrl+L: layout controls, reset pane sizes, and toggle packet-family colors.",
        "Release a divider to save this view's width or height proportion.",
        "Esc, keys, workspace switches and terminal resize cancel an active drag.",
        "NO_COLOR disables packet-family colors; names and directions remain explicit."
    });

    return lines;
}

}
