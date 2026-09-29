#pragma once

namespace m1tmc {

enum class SessionJoinError {
    InvalidSession,
    RequestInitializationFailed,
    RequestFailed,
    AuthenticationRejected,
    UnexpectedResponse
};

}
