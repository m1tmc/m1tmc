#pragma once

namespace m1tmc {

enum class CryptoError {
    RandomGenerationFailed,
    InvalidPublicKey,
    UnsupportedPublicKey,
    RsaEncryptionFailed,
    DigestFailed,
    CipherInitializationFailed,
    CipherUpdateFailed,
    InputTooLarge
};

}
