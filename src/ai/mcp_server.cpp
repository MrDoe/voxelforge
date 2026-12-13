// vf_mcp: Model Context Protocol server exposing voxelforge world editing
// over stdio (newline-delimited JSON-RPC 2.0, per the MCP stdio transport).
//
// Lets any MCP client (opencode, Claude Desktop-style hosts, gemma bridges)
// inspect and modify the layered voxel world. All edits land in the
// ai_edits.vxw layer via EditableWorld, so they persist and join the manifest.
// The running voxelforge instance watches the layer files and hot-reloads its
// SVO within a second - no external repack step involved.
//
// Tools:
//   list_layers                       -> manifest layers + enabled state
//   enable_layer {layer, enabled}     -> rewrite manifest entry
//   probe {x,y,z}                     -> scene signed distance / material
//   ground {x,z}                      -> terrain height + suggested anchor cell
//   add_box {anchor,[size],[material]}
//   add_cylinder {anchor,radius,height,[material]}
//   add_ellipsoid {anchor,radius:[rx,ry,rz],[material]}
//   add_stamp {anchor,cells:[{dx,dy,dz,mat}...]}
//   clear_edits {}
// Anchors are bottom-center lattice cells [0..1023]^3; alternatively pass
// "ground":[x,z] to snap the anchor onto the terrain surface.
#include "ai/tools.hpp"
#include "ai/builders.hpp"
#include "voxel/selector.hpp"
#include "voxel/chunk_index.hpp"
#include "voxel/common.hpp"
#include "voxel/layered_world.hpp"
#include "voxel/editable_world.hpp"
#include "voxel/heightmap.hpp"
#include "voxel/picking.hpp"
#include "voxel/mesh_import.hpp"
#include "voxel/mesh_voxel.hpp"
#include "voxel/scenery.hpp"
#include "voxel/worldfile.hpp"
#include "voxel/micro_field.hpp"
#include "voxel/micro_rig.hpp"
#include "voxel/micro_clip.hpp"

#include <spdlog/spdlog.h>
#include <spdlog/sinks/ansicolor_sink.h>
#include <memory>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <thread>
#include <unistd.h>
#include <limits.h>

using namespace vf;

#include "ai/mcp_server.hpp"
#include "ai/mcp_internal.hpp"

using namespace mcp_detail;

int main()
{
    // CRITICAL: stdout is the MCP transport - all logging must go to stderr
    auto errLog = std::make_shared<spdlog::logger>(
        "mcp_stderr", std::make_shared<spdlog::sinks::ansicolor_stderr_sink_mt>());
    spdlog::set_default_logger(errLog);
    spdlog::set_pattern("%v");
    Server srv;
    srv.init();

    std::string line;
    while (std::getline(std::cin, line)) {
        if (line.empty())
            continue;
        std::string method = jsonGetString(line, "method");
        std::string id = jsonGetId(line);
        bool isNotification = id.empty();
        std::string resultPayload;

        if (method == "initialize") {
            resultPayload =
                "{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},"
                "\"serverInfo\":{\"name\":\"voxelforge\",\"version\":\"1.0\"}}";
        } else if (method == "notifications/initialized" ||
                   method.rfind("notifications/", 0) == 0) {
            continue; // notifications: no response
        } else if (method == "ping") {
            resultPayload = "{}";
        } else if (method == "tools/list") {
            resultPayload = toolSchemas();
            while (!resultPayload.empty() && resultPayload.back() == ' ')
                resultPayload.pop_back();
        } else if (method == "tools/call") {
            // params.name / params.arguments
            size_t pp = line.find("\"params\"");
            std::string params = pp == std::string::npos ? "{}" : line.substr(pp);
            std::string name = jsonGetString(params, "name");
            std::string arguments = "{}";
            size_t ap = params.find("\"arguments\"");
            if (ap != std::string::npos) {
                size_t ob = params.find('{', ap);
                if (ob != std::string::npos) {
                    size_t end = jsonObjectEnd(params, ob);
                    arguments = params.substr(ob, end == std::string::npos
                                                     ? std::string::npos
                                                     : end - ob);
                }
            }
            ToolResult tr = callTool(srv, name, arguments);
            resultPayload = "{\"content\":[{\"type\":\"text\"," + jstr("text") + ":" +
                            jstr(tr.text) + "}]";
            resultPayload += tr.isError ? ",\"isError\":true}" : "}";
        } else if (!method.empty()) {
            if (isNotification)
                continue;
            std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id
                      << ",\"error\":{\"code\":-32601,\"message\":\"method not "
                         "found\"}}\n"
                      << std::flush;
            continue;
        } else {
            continue; // not JSON-RPC enough to answer
        }

        if (isNotification)
            continue;
        std::cout << "{\"jsonrpc\":\"2.0\",\"id\":" << id << ",\"result\":"
                  << resultPayload << "}\n"
                  << std::flush;
    }
    srv.shutdown();
    return 0;
}
