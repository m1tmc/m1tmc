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
            std::cout << "Geometry imported and validated.\n";
            return 0;
        } else if (argc == 4 && arguments[1] == "status") {
            const auto protocol = std::stoi(arguments[2].string());
            const auto geometry = m1tmc::local_geometry(protocol, arguments[3].string());
            if (!geometry) {
                std::cerr << "Compatible geometry is unavailable.\n";
                return 1;
            }
            std::cout << "Validated Minecraft " << geometry->blocks->version.release << " geometry (protocol " << protocol << ").\n";
            return 0;
        } else if (argc != 2 || arguments[1] != "status") {
            std::cerr << "Usage: m1tmc-geometry status [protocol release] | directory | import <generated-directory>\n"
                         "Generate geometry with GeometrySetup.java, official release artifacts and their metadata checksums.\n";
            return 1;
        }
        std::cout << m1tmc::local_geometry_status() << '\n';
        return m1tmc::local_geometry() ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
