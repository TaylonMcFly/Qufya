#ifdef _WIN32

#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"

#include <windows.h>
#include <iostream>

int main() {
    auto server = aidu::ipc::create_platform_server();
    if (!server->start("\\\\.\\pipe\\aidu-session-helper-v1")) {
        std::cerr << "Failed starting Session-1 helper pipe\n";
        return 1;
    }
    while (auto conn = server->accept_one()) {
        aidu::ipc::Frame frame;
        if (!conn->recv_frame(frame)) continue;
        auto req = aidu::ipc::EnvelopeMsg::decode(frame.payload);
        aidu::ipc::EnvelopeMsg resp;
        resp.kind = aidu::ipc::EnvelopeMsg::BodyKind::Method;
        if (!req) {
            resp.kind = aidu::ipc::EnvelopeMsg::BodyKind::Error;
            resp.error = {"BAD_REQUEST", "invalid envelope", false};
        } else if (req->method == "mouse_move") {
            POINT pt{};
            GetCursorPos(&pt);
            resp.raw_json = "{\"ok\":true,\"x\":" + std::to_string(pt.x) +
                            ",\"y\":" + std::to_string(pt.y) + "}";
        } else if (req->method == "desktop_info") {
            int w = GetSystemMetrics(SM_CXSCREEN);
            int h = GetSystemMetrics(SM_CYSCREEN);
            resp.raw_json = "{\"width\":" + std::to_string(w) + ",\"height\":" + std::to_string(h) + "}";
        } else {
            resp.raw_json = "{\"ok\":true,\"method\":\"" + req->method + "\"}";
        }
        auto bytes = resp.encode();
        conn->send_frame(0, aidu::ipc::kFlagResp, bytes);
    }
    return 0;
}

#else
int main() { return 0; }
#endif
