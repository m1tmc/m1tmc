#pragma once

#include <cstddef>
#include <vector>

namespace m1tmc {

struct EncryptionResponsePacket {
    std::vector<std::byte> encrypted_shared_secret;
    std::vector<std::byte> encrypted_verify_token;
};

}
