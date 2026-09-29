#pragma once

namespace m1tmc {

enum class ProtocolState {
    Handshake,
    Status,
    Login,
    Configuration,
    Play
};

}
