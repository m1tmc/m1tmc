// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "protocol/ProtocolVersion.hpp"

#include <boost/asio/io_context.hpp>

#include <expected>
#include <functional>
#include <memory>
#include <stop_token>

namespace m1tmc {

class EntityReferencePreparation {
public:
    using Generate = std::function<std::expected<void, std::string>(const GeometryDatasetVersion&, std::stop_token)>;

    explicit EntityReferencePreparation(boost::asio::io_context& context, Generate generate = {});
    ~EntityReferencePreparation();
    EntityReferencePreparation(const EntityReferencePreparation&) = delete;
    EntityReferencePreparation& operator=(const EntityReferencePreparation&) = delete;

    void request(std::int32_t protocol, std::string_view release);
    std::string status(std::int32_t protocol, std::string_view release) const;

private:
    struct State;
    std::unique_ptr<State> state;
};

}
