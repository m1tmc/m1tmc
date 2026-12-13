#include "control/ProgramOperations.hpp"

#include <algorithm>

namespace m1tmc {

using nlohmann::json;
using std::string;
using std::unexpected;
using std::to_string;

ProgramOperations::~ProgramOperations() {
    stop(true);
}

std::expected<void, string> ProgramOperations::start(const ExperimentScript& program, std::string_view text, const ProgramAccess& access, std::uint64_t number) {
    for (const auto& [name, definition] : program.datasets) {
        if (!access.datasets.contains(name) || !access.datasets.at(name).is_absolute()) {
            return unexpected("Authorize a local SQLite file for dataset " + name + ".");
        }
    }

    std::map<string, WebhookBinding> bindings;

    for (const auto& [name, kind] : program.webhooks) {
        if (!access.delivery || !access.destinations.contains(name) || access.destinations.at(name).kind != kind) {
            return unexpected("Authorize a matching named destination for " + name + ".");
        }

        const auto& binding = access.destinations.at(name);
        const auto& destination = binding.destination.empty() ? name : binding.destination;
        destinations.emplace(name, destination);
        bindings.emplace(destination, binding);
    }

    datasets = program.datasets;
    webhooks = program.webhooks;
    definitions = program.temporal;
    scheduled = !program.handlers.empty();
    nodes = access.nodes;
    session = number;
    generation = access.metadata.value("proxy_generation", std::uint64_t{0});
    run = access.run.empty() ? operation_id() : access.run;

    if (!bindings.empty()) {
        if (!access.delivery->begin(run, std::move(bindings))) {
            return unexpected("Delivery authorization or capacity is unavailable.");
        }

        queue = access.delivery;
    }

    if (!program.datasets.empty()) {
        auto metadata = access.metadata;
        metadata["id"] = run;
        metadata["session_number"] = session;
        metadata["protocol"] = program.protocol_version;
        metadata["workflow"]["submitted_source"] = text;
        metadata["workflow"]["title"] = metadata.value("title", "Script");

        if (!program.temporal.empty() && !metadata.contains("temporal_semantics")) {
            metadata["temporal_semantics"] = "Known requires comparable history. Complete requires an observed window without truncation.";
        }

        storage = std::make_unique<ProgramStorage>(program.datasets, access.datasets, std::move(metadata));
    }

    return {};
}

string ProgramOperations::node(std::size_t line) const {
    return nodes.contains(line) ? nodes.at(line) : to_string(line);
}

void ProgramOperations::event(const ExperimentEvents::Pending& item, const ExperimentHandler& handler, const json& value) {
    if (item.epoch != epoch) {
        temporal.invalidate();
        epoch = item.epoch;
    }

    temporal.advance(std::chrono::duration_cast<std::chrono::microseconds>(item.observed.time_since_epoch()).count());
    source = node(handler.line);
    identity.clear();
    sub_index = item.sub_index;
    insertions.clear();
    quality = json::object();

    if (handler.snapshot) {
        const auto& entity = item.snapshot;
        identity = entity.at("world").get<string>() + "/" + entity.at("lifetime").get<string>() + "/" + entity.at("id").dump();

        if (!entity.at("positionKnown").get<bool>()) {
            temporal.invalidate(identity);
        }
    } else if (item.event.spatial) {
        const auto& entity = item.event.spatial->entity;
        identity = to_string(item.event.spatial->world) + "/" + to_string(entity.lifetime) + "/" + to_string(entity.id);
    }

    if (std::ranges::any_of(datasets, [](const auto& entry) { return !entry.second.table; })) {
        packet = value;

        for (const auto* key : {"payload", "fields", "exactFields", "unavailableFields"}) {
            packet.erase(key);
        }
    } else if (handler.snapshot) {
        packet = {{"entity", item.snapshot}};
    } else {
        packet = nullptr;
    }
}

json ProgramOperations::observe(const ExperimentStep& step, const Evaluate& evaluate) {
    const auto& definition = definitions.at(step.expression);
    const auto& arguments = *step.input;
    const auto read = [&](const string& field, json fallback) {
        return arguments.contains(field) ? evaluate(arguments.at(field), "/" + field).value_or(json(nullptr)) : fallback;
    };

    const auto key = read("key", "");
    const auto match = read("match", true);
    json value;

    if (definition.operation == "region") {
        const auto region = parse_experiment_region(arguments.at("region"));
        const auto& entity = packet.at("entity");

        if (region && entity.at("positionKnown") == true && entity.at("dimension") == region->dimension) {
            value = region->contains({entity.at("x").get<double>(), entity.at("y").get<double>(), entity.at("z").get<double>()});
        }
    } else if (match == true) {
        value = read("value", 1);
    }

    if (packet.contains("entity") && packet["entity"].value("lifetimeKnown", true) == false) {
        value = nullptr;
    }

    if (!scheduled) {
        const auto time = std::chrono::steady_clock::now().time_since_epoch();
        temporal.advance(std::chrono::duration_cast<std::chrono::microseconds>(time).count());
    }

    const auto result = temporal.observe(step.expression, definition, identity, key, value, match);

    for (const auto* field : {"known", "complete", "status"}) {
        if (result.contains(field)) {
            quality[node(step.line)][field] = result.at(field);
        }
    }

    return result;
}

json ProgramOperations::evidence(const ExperimentStep& step, const json& row, const string& warning) {
    auto kind = "workflow:" + node(step.line);
    json observation;
    const bool entity = packet.contains("entity");

    if (entity || !quality.empty()) {
        observation = {
            {"source_node", source},
            {"observation", entity ? "entity_position" : "packet"},
            {"dropped_events_before", packet.at("droppedEventsBefore")},
            {"temporal", quality}
        };

        if (entity) {
            observation["entity"] = packet.at("entity");
            kind += ":entity:" + to_string(sub_index);
        }
    }

    const auto ordinal = insertions[step.line]++;
    if (ordinal) {
        kind += ":row:" + to_string(ordinal);
    }

    return json::array({
        packet.at("timestampUnixUs"),
        packet.at("elapsedUs"),
        packet.at("sessionId"),
        to_string(session),
        to_string(generation),
        packet.at("protocolVersion"),
        packet.at("protocolGeneration"),
        packet.at("state"),
        packet.at("direction"),
        packet.at("sequence"),
        packet.at("id"),
        packet.at("name"),
        packet.at("payloadSize"),
        nullptr,
        nullptr,
        packet.at("decodeStatus"),
        warning,
        observation,
        row,
        kind
    });
}

std::expected<void, string> ProgramOperations::insert(const ExperimentStep& step, const Evaluate& evaluate) {
    const auto& schema = datasets.at(step.name);
    const auto& expression = *step.input;
    json row = json::object();
    string warning;

    if (!expression.contains("fields")) {
        const auto value = evaluate(expression, {});

        if (!value || !value->is_object()) {
            return unexpected(value ? "Expected an object for the row." : value.error());
        }

        row = *value;
    } else {
        const auto& fields = expression.at("fields");
        const auto order = expression.find("order");
        std::size_t index = 0;

        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const auto name = order == expression.end() ? it.key() : order->at(index++).get<string>();
            const auto& field = fields.at(name);
            const auto column = std::ranges::find(schema.columns, name, &DatasetColumn::name);

            if (column == schema.columns.end()) {
                return unexpected("Unknown dataset column " + name + ".");
            }

            const auto value = evaluate(field, "/fields/" + name);

            if (value) {
                row[name] = *value;
            } else {
                bool missing = value.error().starts_with("Value path is missing or invalid:");

                if (column->optional && schema.table && field.contains("get") && field.at("input").contains("packet")) {
                    const auto input = evaluate(field.at("input"), "/fields/" + name + "/input");
                    const json::json_pointer pointer(field.at("get").get<string>());
                    missing |= input && input->contains(pointer) && input->at(pointer).is_null();
                }

                if (!column->optional || !missing) {
                    return unexpected(name + ": " + value.error());
                }
            }
        }
    }

    for (const auto& column : schema.columns) {
        const auto& name = column.name;

        if (!row.contains(name) && column.optional) {
            ++mapping.unavailable;
            warning += name + " unavailable. ";
            row[name] = nullptr;
        }

        if (!row.contains(name)) {
            return unexpected("Missing required column " + name + ".");
        }

        if (schema.table) {
            if (const auto error = dataset_value_error(column, row.at(name))) {
                return unexpected(name + ": " + *error);
            }
        } else if (!(column.optional && row.at(name).is_null()) && !experiment_input_matches(row.at(name), column.type)) {
            return unexpected("Incompatible type for " + name + ".");
        }
    }

    if (row.size() != schema.columns.size()) {
        return unexpected("Row contains undeclared columns.");
    }

    for (const auto& summary : quality) {
        if (!summary.value("known", true) || !summary.value("complete", true)) {
            warning += "Temporal evidence is partial.";
            break;
        }
    }

    auto details = schema.table ? json{} : evidence(step, row, warning);
    return storage->insert({step.name, step.line, std::move(row), std::move(details)});
}

std::expected<string, string> ProgramOperations::output(const ExperimentStep& step, const Evaluate& evaluate) {
    const auto reject = [&](const string& reason) -> std::expected<string, string> {
        ++mapping.rejected;
        mapping.issue = "Line " + to_string(step.line) + ": " + reason;

        if (step.tolerate_missing) {
            return "Rejected. " + mapping.issue;
        }

        return unexpected(reason);
    };

    if (step.filter) {
        const auto filter = evaluate(*step.filter, "/where");

        if (!filter || !filter->is_boolean()) {
            return reject(filter ? "Expected a boolean filter." : filter.error());
        }

        if (*filter == false) {
            ++mapping.filtered;
            return "Filtered";
        }
    }

    if (step.action == ExperimentAction::Insert) {
        if (const auto result = insert(step, evaluate); !result) {
            return reject(result.error());
        }

        return "Row queued";
    }

    const auto message = evaluate(*step.input, {});
    if (!message) {
        return reject(message.error());
    }

    const auto kind = webhooks.at(step.name);
    auto body = encode_webhook(kind, *message);
    if (!body) {
        return reject(body.error());
    }

    if (!queue->submit(run, node(step.line), destinations.at(step.name), kind, std::move(*body))) {
        return reject("Delivery was throttled, disabled or the queue is full.");
    }

    return "Webhook queued";
}

void ProgramOperations::stop(bool cancel, const ExperimentEvents* events) {
    if (storage) {
        std::uint64_t dropped = 0;
        if (events) {
            for (const auto& handler : events->stats) {
                dropped += handler.dropped;
            }
        }

        storage->finish(cancel, {
            {"queue_dropped", dropped},
            {"filtered_rows", mapping.filtered},
            {"rejected_rows", mapping.rejected},
            {"unavailable_values", mapping.unavailable},
            {"temporal_resets", temporal.stats.resets},
            {"temporal_expired", temporal.stats.expired},
            {"temporal_evicted", temporal.stats.evicted},
            {"temporal_invalid", temporal.stats.invalid},
            {"temporal_truncated", temporal.stats.truncated}
        });
    }

    if (queue && !delivery_ended && (cancel || !queue->stats(run).pending())) {
        delivery_ended = true;
        final_receipts = queue->end(run);
        receipts = queue->stats(run);

        if (!receipts.pending()) {
            queue.reset();
        }
    }
}

void ProgramOperations::wait_for_outputs() {
    if (storage) {
        storage->join();
    }

    if (final_receipts.valid()) {
        final_receipts.wait();
    }
}

bool ProgramOperations::authorized() const {
    return !queue || queue->authorized(run);
}

DeliveryStats ProgramOperations::delivery_status() const {
    if (final_receipts.valid() && final_receipts.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        return final_receipts.get();
    }

    return delivery_ended ? receipts : queue ? queue->stats(run) : DeliveryStats{};
}

bool ProgramOperations::pending() const {
    return (storage && !storage->status().closed) || delivery_status().pending();
}

void ProgramOperations::snapshot(ExperimentSnapshot& snapshot) const {
    auto& datasets = snapshot.datasets;
    datasets = storage ? storage->status() : DatasetStatus{};
    datasets.filtered = mapping.filtered;
    datasets.rejected = mapping.rejected;
    datasets.issue = mapping.issue;
    datasets.unavailable = mapping.unavailable;
    snapshot.deliveries = delivery_status();
    snapshot.storage_open = storage && !datasets.closed;
    snapshot.histories = temporal.snapshot();
    snapshot.temporal = temporal.stats;
}

}
