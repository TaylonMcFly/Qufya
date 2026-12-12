#include "tests/cpp/test_harness.hpp"
#include "core/ipc/framed_transport.hpp"
#include "core/ipc/proto_wire.hpp"

#include <chrono>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace aidu::ipc;

AIDU_TEST(proto_envelope_roundtrip) {
    EnvelopeMsg env;
    env.seq = 42;
    env.idempotency_key = "idem-99";
    env.session_epoch = 7;
    env.kind = EnvelopeMsg::BodyKind::HelloAck;
    env.hello_ack = {7, 3, "deadbeef", "windows"};
    env.action = "ping";
    env.raw_json = "{\"ok\":true}";

    auto wire = env.encode();
    auto dec = EnvelopeMsg::decode(wire);
    AIDU_ASSERT(dec.has_value());
    AIDU_ASSERT(dec->seq == 42);
    AIDU_ASSERT(dec->idempotency_key == "idem-99");
    AIDU_ASSERT(dec->kind == EnvelopeMsg::BodyKind::HelloAck);
    AIDU_ASSERT(dec->hello_ack.session_epoch == 7);
    AIDU_ASSERT(dec->hello_ack.config_sha256 == "deadbeef");
    AIDU_ASSERT(dec->action == "ping");
    AIDU_ASSERT(dec->raw_json == "{\"ok\":true}");
}

AIDU_TEST(framed_pipe_or_uds_backpressure_and_roundtrip) {
#ifdef _WIN32
    std::string ep = "\\\\.\\pipe\\aidu-test-ipc-" + std::to_string(GetCurrentProcessId());
#else
    std::string ep = "/tmp/aidu-test-ipc.sock";
#endif
    auto srv = create_platform_server();
    AIDU_ASSERT(srv->start(ep));

    std::thread server_thread([&]() {
        auto conn = srv->accept_one();
        if (!conn) return;
        Frame f;
        while (conn->recv_frame(f)) {
            if (f.flags & kFlagReq) {
                auto env = EnvelopeMsg::decode(f.payload);
                EnvelopeMsg resp;
                resp.seq = env->seq;
                resp.kind = EnvelopeMsg::BodyKind::Pong;
                resp.pong_ms = env->ping_ms;
                resp.pong_epoch = 1;
                auto b = resp.encode();
                conn->send_frame(f.stream_id, kFlagResp, b);
                break;
            }
        }
    });

    auto cli = connect_platform_client(ep, 3000);
    AIDU_ASSERT(cli != nullptr);
    AIDU_ASSERT(cli->peer().authenticated);

    // Verify credit-based backpressure stops oversized stream sends above 256 KB window
    std::vector<uint8_t> big(kDefaultStreamWindowBytes, 0xAB);
    AIDU_ASSERT(cli->send_frame(1, kFlagStreamData, big));
    AIDU_ASSERT(cli->available_send_window(1) == 0);
    std::vector<uint8_t> one(1, 0x01);
    AIDU_ASSERT(!cli->send_frame(1, kFlagStreamData, one)); // Must block/refuse until WINDOW_UPDATE
    cli->credit_remote_window(1, 1024);
    AIDU_ASSERT(cli->send_frame(1, kFlagStreamData, one));

    EnvelopeMsg ping;
    ping.seq = 9;
    ping.kind = EnvelopeMsg::BodyKind::PingMs;
    ping.ping_ms = 123456;
    auto pb = ping.encode();
    AIDU_ASSERT(cli->send_frame(0, kFlagReq, pb));

    Frame resp;
    AIDU_ASSERT(cli->recv_frame(resp));
    auto dec = EnvelopeMsg::decode(resp.payload);
    AIDU_ASSERT(dec && dec->kind == EnvelopeMsg::BodyKind::Pong && dec->pong_ms == 123456);

    cli->close();
    srv->stop();
    server_thread.join();
}
