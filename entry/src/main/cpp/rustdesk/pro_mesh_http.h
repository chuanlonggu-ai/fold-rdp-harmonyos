#pragma once

#include <string>

namespace RustDeskProMesh {
struct Response {
    int status = 0;
    std::string body;
};

// Uses only the authenticated, caller-owned stream returned by fold_mesh_dial.
Response Request(const std::string& baseUrl, const std::string& path,
                 const std::string& method, const std::string& token, const std::string& body);
}
