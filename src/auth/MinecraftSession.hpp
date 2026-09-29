#pragma once

#include <string>

namespace m1tmc {

struct MinecraftSession {
    std::string access_token;
    std::string profile_identifier;
    std::string profile_name;
};

}
