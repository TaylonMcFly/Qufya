#include "broker/executors/gui_input_exec.hpp"
#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wtsapi32.h>
#endif

namespace aidu::broker {

ExecResult execute_gui_input_action(const std::string& target, const std::string& args_json) {
#ifdef _WIN32
    DWORD session_id = WTSGetActiveConsoleSessionId();
    if (session_id == 0xFFFFFFFFU) {
        return {1, "", "ERR_NO_INTERACTIVE_DESKTOP: no active console session"};
    }
    // Bridge to Session-1 interactive helper over authenticated pipe
    auto conn = ipc::connect_platform_client("\\\\.\\pipe\\aidu-session-helper-v1", 1000);
    if (!conn) {
        return {1, "", "ERR_NO_INTERACTIVE_DESKTOP: session helper not running in Session " +
                           std::to_string(session_id)};
    }
    ipc::EnvelopeMsg env;
    env.kind = ipc::EnvelopeMsg::BodyKind::Method;
    env.method = target;
    env.raw_json = args_json;
    auto bytes = env.encode();
    if (!conn->send_frame(0, ipc::kFlagReq, bytes)) {
        return {1, "", "failed sending request to session helper"};
    }
    ipc::Frame resp;
    if (!conn->recv_frame(resp)) {
        return {1, "", "session helper closed connection"};
    }
    auto dec = ipc::EnvelopeMsg::decode(resp.payload);
    if (!dec) return {1, "", "invalid response from session helper"};
    if (dec->kind == ipc::EnvelopeMsg::BodyKind::Error) {
        return {1, "", dec->error.message};
    }
    return {0, dec->raw_json, ""};
#else
    (void)target;
    (void)args_json;
    return {1, "", "Linux gui.input requires ydotool/uinput daemon socket"};
#endif
}

} // namespace aidu::broker
