// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "control/TemporalHistory.hpp"
#include "control/ProgramEvents.hpp"

namespace m1tmc {

class ProgramOperations {
public:
    using Evaluate = std::function<std::expected<nlohmann::json, std::string>(const nlohmann::json&, const std::string&)>;

    ~ProgramOperations();
    std::expected<void, std::string> start(const Program& script, std::string_view source, const ProgramAccess& access, std::uint64_t session);
    void event(const ProgramEvents::Pending& item, const ProgramHandler& handler, const nlohmann::json& value);
    nlohmann::json observe(const ProgramStep& step, const Evaluate& evaluate);
    std::expected<std::string, std::string> output(const ProgramStep& step, const Evaluate& evaluate);
    void stop(bool cancel, const ProgramEvents* events = nullptr);
    void wait_for_outputs();
    bool pending() const;
    bool authorized() const;
    void snapshot(ProgramSnapshot& snapshot) const;
    std::unique_ptr<ProgramStorage> storage;

private:
    std::string node(std::size_t line) const;
    nlohmann::json evidence(const ProgramStep& step, const nlohmann::json& row, const std::string& warning);
    std::expected<void, std::string> insert(const ProgramStep& step, const Evaluate& evaluate);

    DatasetDefinitions datasets;
    WebhookRequirements webhooks;
    std::map<std::string, std::string> destinations;
    std::map<std::string, TemporalDefinition> definitions;
    bool scheduled = false;
    std::shared_ptr<DeliveryQueue> queue;
    std::string run;
    bool delivery_ended = false;
    DeliveryStats receipts;
    std::shared_future<DeliveryStats> final_receipts;
    DeliveryStats delivery_status() const;
    DatasetStatus mapping;
    std::map<std::size_t, std::string> nodes;
    TemporalHistory temporal;
    std::uint64_t epoch = 0;
    std::string identity;
    std::string source;
    std::uint64_t session = 0;
    std::uint64_t generation = 0;
    nlohmann::json packet;
    nlohmann::json quality;
    std::size_t sub_index = 0;
    std::map<std::size_t, std::size_t> insertions;
};

}
