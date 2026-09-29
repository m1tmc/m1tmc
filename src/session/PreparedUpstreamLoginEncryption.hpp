#pragma once

#include "crypto/MinecraftSharedSecret.hpp"
#include "protocol/login/EncryptionResponsePacket.hpp"

#include <string>

namespace m1tmc {

struct PreparedUpstreamLoginEncryption {
    MinecraftSharedSecret shared_secret;
    std::string server_hash;
    EncryptionResponsePacket encryption_response;
};

}
