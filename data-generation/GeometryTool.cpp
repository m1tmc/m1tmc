#include "protocol/LocalGeometry.hpp"
#include "platform/Files.hpp"

#include <iostream>
#include <vector>

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    const std::vector<std::filesystem::path> arguments(argv, argv + argc);
    try {
        if (argc == 2 && arguments[1] == "directory") {
            const auto path = m1tmc::local_geometry_directory();
            if (path.empty()) {
                return 1;
            }
            std::filesystem::create_directories(path.parent_path());
            m1tmc::create_private_directory(path);
            const auto text = path.u8string();
            std::cout.write(reinterpret_cast<const char*>(text.data()), text.size());
            std::cout << '\n';
            return 0;
        }
        if (argc == 3 && arguments[1] == "import") {
            const auto result = m1tmc::import_local_geometry(arguments[2]);
            if (!result) {
                std::cerr << result.error() << '\n';
                return 1;
            }
        } else if (argc != 2 || arguments[1] != "status") {
            std::cerr << "Usage: m1tmc-geometry status | directory | import <generated-directory>\n"
                         "Generate optional geometry using Java 21+ and GeometrySetup.java with an official 1.21.8 server JAR.\n";
            return 1;
        }
        std::cout << m1tmc::local_geometry_status() << '\n';
        return m1tmc::local_geometry() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
