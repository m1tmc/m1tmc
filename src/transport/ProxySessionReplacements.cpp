// SPDX-License-Identifier: MPL-2.0

#include "transport/ProxySession.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

namespace m1tmc {

using boost::system::error_code;
using std::byte;
using std::expected;
using std::int64_t;
using std::max;
using std::shared_ptr;
using std::size_t;
using std::string;
using std::uint64_t;
using std::unexpected;
using std::vector;
using std::chrono::duration_cast;
using std::chrono::milliseconds;

expected<void, string> ProxySession::arm_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, ReplacementCompletion completion, ExecutionPermission permission) {
    const auto armed = add_script_replacement(packet, direction, timeout_ms, "Script", std::move(completion), std::move(permission), false);

    if (!armed) {
        return unexpected(armed.error());
    }

    return {};
}

void ProxySession::cancel_script_replacement() {
    for (auto& rule : script_replacements) {
        if (!rule.managed) {
            rule.packet.cancel();
            rule.completion = {};
            rule.view.active = false;
            rule.view.message = "Stopped.";
        }
    }

    schedule_script_replacement_timeout();
}

expected<uint64_t, string> ProxySession::arm_interception_rule(const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, string name, ExecutionPermission permission) {
    if (!packet.rule ||
        name.empty() ||
        name.size() > 96 ||
        name.find_first_of("\r\n\t") != string::npos) {
        return unexpected("A native rule requires an immutable compiled rule and a name of 1..96 bytes.");
    }

    return add_script_replacement(packet, direction, timeout_ms, std::move(name), {}, std::move(permission), true);
}

void ProxySession::disarm_interception_rule(uint64_t id) {
    for (auto& rule : script_replacements) {
        if (rule.managed && rule.packet.active() && (!id || rule.view.id == id)) {
            rule.view.permission->store(false);
            rule.packet.cancel();
            rule.view.active = false;
            rule.view.message = "Disabled explicitly.";
        }
    }

    schedule_script_replacement_timeout();
}

vector<PacketReplacementSnapshot> ProxySession::interception_rules() {
    expire_script_replacement();
    vector<PacketReplacementSnapshot> result;

    for (const auto& rule : script_replacements) {
        if (rule.managed) {
            auto view = rule.view;

            if (view.active && !view.continuous) {
                view.remaining_ms = max<int64_t>(0, duration_cast<milliseconds>(rule.packet.deadline() - PacketReplacement::Clock::now()).count());
            }

            result.push_back(std::move(view));
        }
    }

    return result;
}

bool ProxySession::script_replacement_active() const {
    return std::any_of(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return rule.packet.active(); });
}

expected<uint64_t, string> ProxySession::add_script_replacement(const PacketReplacementRequest& packet, PacketDirection direction, uint64_t timeout_ms, string name, ReplacementCompletion completion, ExecutionPermission permission, bool managed) {
    expire_script_replacement();

    if (!can_inject()) {
        return unexpected("Replacement requires an active encrypted Play session with a supported protocol.");
    }

    if (interception.armed() || interception.head()) {
        return unexpected("Manual interception is active; disable it before a script replacement.");
    }

    const auto active = std::count_if(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return rule.packet.active(); });

    if (static_cast<size_t>(active) >= MAXIMUM_INTERCEPTION_RULES) {
        return unexpected("At most four interception rules may be active per session.");
    }

    if (active) {
        const bool exclusive = !managed || std::any_of(script_replacements.begin(), script_replacements.end(), [](const auto& rule) {
            return rule.packet.active() && !rule.managed;
        });

        if (exclusive) {
            return unexpected("Stop the script replacement before enabling native rules.");
        }
    }

    const PacketContext context{*client_protocol_version, protocol_state, direction};
    ScriptReplacement entry;
    const auto allowed = permission ? permission : std::make_shared<std::atomic<bool>>(true);
    const auto armed = entry.packet.arm(packet, context, timeout_ms, PacketReplacement::Clock::now(), allowed);

    if (!armed) {
        return unexpected(armed.error());
    }

    entry.managed = managed;
    entry.completion = std::move(completion);
    entry.view.id = ++next_replacement;
    entry.view.protocol_generation = protocol_generation;
    entry.view.name = std::move(name);
    entry.view.context = context;
    entry.view.identifier = packet.packet.identifier;
    entry.view.continuous = packet.rule && packet.rule->continuous;
    entry.view.active = true;
    entry.view.decision = packet.rule ? packet.rule->decision : "modify";
    entry.view.message = "Enabled. The first matching predicate decides.";

    if (managed) {
        entry.view.permission = allowed;
    }

    while (script_replacements.size() >= 16) {
        const auto old = std::find_if(script_replacements.begin(), script_replacements.end(), [](const auto& rule) { return !rule.packet.active(); });
        script_replacements.erase(old);
    }

    const auto id = entry.view.id;
    script_replacements.push_back(std::move(entry));
    schedule_script_replacement_timeout();

    return id;
}

void ProxySession::stage_script_replacement(PlayPacketEvent event, const MinecraftPacket& outgoing, vector<byte> frame, vector<byte>& output) {
    const PacketContext context = event.original.context;
    const uint64_t sequence = event.sequence;
    expire_script_replacement();
    PacketReplacementResult result;
    result.frame = std::move(frame);
    ReplacementCompletion completion;
    bool reschedule_timeout = false;

    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }

        auto offered = rule.packet.offer(outgoing, context, sequence, std::move(result.frame), compression_threshold, PacketReplacement::Clock::now(), &event);
        const bool active = rule.packet.active();
        const bool selected = rule.managed ? offered.selected || (offered.completion && !*offered.completion) : offered.completion.has_value();

        if (selected || !active) {
            rule.view.active = active;
            reschedule_timeout = reschedule_timeout || !active;

            if (offered.completion) {
                if (*offered.completion) {
                    ++rule.view.accepted;
                    rule.view.accepted_sequence = **offered.completion;
                    rule.view.message = active ? "Enabled. Forwarding decision staged." : "Completed; forwarding decision staged.";
                } else {
                    rule.view.failed = !rule.view.permission || rule.view.permission->load();
                    rule.view.message = offered.completion->error();
                }

                completion = active ? rule.completion : std::move(rule.completion);
            }

            if (!active && rule.view.permission) {
                rule.view.permission->store(false);
            }
        }

        result = std::move(offered);

        if (selected) {
            break;
        }

        result.completion.reset();
        result.decision.clear();
    }

    if (reschedule_timeout) {
        schedule_script_replacement_timeout();
    }

    publish_event(std::move(event));

    if (!connection_closed) {
        if (!result.frame.empty()) {
            const auto& packet = result.replacement ? *result.replacement : outgoing;
            if (observe_interface(context, packet.identifier, packet.payload, output)) {
                result.frame.clear();
            }
        }
        output.insert(output.end(), result.frame.begin(), result.frame.end());

        if (result.completion) {
            if (result.decision.empty()) {
                result.decision = "script_replacement_failed";
            }

            auto decision = play_event_source.make_interception_event(context, outgoing.identifier, sequence, std::move(result.decision), 0, 0);
            decision.interception->replacement = std::move(result.replacement);
            publish_event(std::move(decision));
        }
    }

    if (completion) {
        if (connection_closed) {
            completion(unexpected("Session closed before replacement."));
        } else if (result.completion) {
            completion(std::move(*result.completion));
        }
    }
}

void ProxySession::schedule_script_replacement_timeout() {
    if (interception.armed() || interception.head()) {
        return;
    }

    auto deadline = PacketReplacement::Clock::time_point::max();

    for (const auto& rule : script_replacements) {
        if (rule.packet.active()) {
            deadline = std::min(deadline, rule.packet.deadline());
        }
    }

    cancel_interception_timeout();

    if (connection_closed || deadline == PacketReplacement::Clock::time_point::max()) {
        return;
    }

    interception_timer.expires_at(deadline);
    const shared_ptr<ProxySession> session = shared_from_this();
    interception_timer.async_wait([session](const error_code& error) {
        if (!error) {
            session->expire_script_replacement();
        }
    });
}

void ProxySession::expire_script_replacement(PacketReplacement::Clock::time_point now) {
    vector<std::pair<ReplacementCompletion, string>> completions;
    bool changed = false;

    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }

        const bool cancelled = rule.packet.permission_revoked();
        const bool invalid = !can_inject() ||
                             rule.view.protocol_generation != protocol_generation ||
                             rule.view.context.state != protocol_state ||
                             rule.view.context.protocol_version != client_protocol_version;

        if (!cancelled && !invalid && now < rule.packet.deadline()) {
            continue;
        }

        changed = true;
        rule.packet.cancel();
        rule.view.active = false;

        if (invalid) {
            rule.view.message = "Replacement invalidated; session or protocol generation changed.";
        } else if (cancelled) {
            rule.view.message = "Replacement cancelled; source or permission invalidated.";
        } else {
            rule.view.message = "Replacement timed out before a qualifying packet arrived.";
        }

        if (rule.view.permission) {
            rule.view.permission->store(false);
        }

        if (rule.completion) {
            completions.emplace_back(std::move(rule.completion), rule.view.message);
        }
    }

    if (changed) {
        schedule_script_replacement_timeout();
    }

    for (auto& [completion, reason] : completions) {
        completion(unexpected(std::move(reason)));
    }
}

vector<ReplacementCompletion> ProxySession::cancel_script_replacements(const string& reason) {
    vector<ReplacementCompletion> completions;

    for (auto& rule : script_replacements) {
        if (!rule.packet.active()) {
            continue;
        }

        rule.packet.cancel();
        rule.view.active = false;
        rule.view.message = reason;

        if (rule.view.permission) {
            rule.view.permission->store(false);
        }

        if (rule.completion) {
            completions.push_back(std::move(rule.completion));
        }
    }

    cancel_interception_timeout();

    return completions;
}

}
