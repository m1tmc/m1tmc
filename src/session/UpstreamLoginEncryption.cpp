#include "session/UpstreamLoginEncryption.hpp"

#include "crypto/MinecraftCrypto.hpp"

#include <expected>
#include <utility>

namespace m1tmc {

using std::expected;
using std::move;
using std::unexpected;

expected<PreparedUpstreamLoginEncryption, CryptoError> prepare_upstream_login_encryption(
    const EncryptionRequestPacket& encryption_request
) {
    auto shared_secret = generate_minecraft_shared_secret();

    if (!shared_secret) {
        return unexpected(shared_secret.error());
    }

    auto server_hash = compute_minecraft_server_hash(encryption_request.server_identifier, *shared_secret, encryption_request.public_key);

    if (!server_hash) {
        return unexpected(server_hash.error());
    }

    auto encrypted_shared_secret = encrypt_with_minecraft_server_public_key(encryption_request.public_key, *shared_secret);

    if (!encrypted_shared_secret) {
        return unexpected(encrypted_shared_secret.error());
    }

    auto encrypted_verify_token = encrypt_with_minecraft_server_public_key(encryption_request.public_key, encryption_request.verify_token);

    if (!encrypted_verify_token) {
        return unexpected(encrypted_verify_token.error());
    }

    EncryptionResponsePacket encryption_response{
        move(*encrypted_shared_secret),
        move(*encrypted_verify_token)
    };

    return PreparedUpstreamLoginEncryption{
        *shared_secret,
        move(*server_hash),
        move(encryption_response)
    };
}

}
