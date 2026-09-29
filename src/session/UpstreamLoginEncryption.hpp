#pragma once

#include "crypto/CryptoError.hpp"
#include "protocol/login/EncryptionRequestPacket.hpp"
#include "session/PreparedUpstreamLoginEncryption.hpp"

#include <expected>

namespace m1tmc {

std::expected<PreparedUpstreamLoginEncryption, CryptoError> prepare_upstream_login_encryption(
    const EncryptionRequestPacket& encryption_request
);

}
