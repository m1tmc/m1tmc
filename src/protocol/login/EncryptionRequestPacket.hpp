#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace m1tmc {

struct EncryptionRequestPacket {
    std::string server_identifier;
    std::vector<std::byte> public_key;
    std::vector<std::byte> verify_token;
    bool should_authenticate;
};

}
