#pragma once

namespace m1tmc {

enum class MinecraftAuthenticationError {
    InvalidClientIdentifier,
    RequestInitializationFailed,
    RequestFailed,
    InvalidResponse,
    DeviceAuthorizationFailed,
    AuthorizationDeclined,
    AuthorizationExpired,
    MicrosoftAuthenticationFailed,
    XboxAuthenticationFailed,
    XstsAuthenticationFailed,
    MinecraftApplicationNotAuthorized,
    MinecraftAuthenticationFailed,
    MinecraftProfileFailed
};

}
