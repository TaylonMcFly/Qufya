#include "core/config_sync/config_sync.hpp"
#include "ui/ipc/ui_ipc_client.hpp"

#include <QCoreApplication>
#include <QTimer>
#include <filesystem>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (argc != 3) return 2;
    aidu::config::ConfigSync cfg{std::filesystem::path(argv[1])};
    std::string error;
    if (!cfg.load(error)) return 3;
    aidu::ui::UiIpcClient ipc(cfg);
    int late_chunks = 0;
    int stop_results = 0;
    bool terminal_received = false;
    bool stop_accepted = false;
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_chunk_received, &app,
                     [&](const QString&, const QString&, const QString&, bool, int, const QString&) {
                         ++late_chunks;
                     });
    QObject::connect(&ipc, &aidu::ui::UiIpcClient::chat_stop_finished, &app,
                     [&](const QString& thread_id, bool terminal) {
                         if (thread_id != "cancel-race") return;
                         ++stop_results;
                         terminal_received = terminal;
                         QTimer::singleShot(50, &app, &QCoreApplication::quit);
                     });
    ipc.send_chat("cancel race", "high", {}, "text_reasoning", "/tmp", "cancel-race");
    QTimer::singleShot(100, &app, [&]() { stop_accepted = ipc.cancel_chat(); });
    QTimer::singleShot(2500, &app, &QCoreApplication::quit);
    app.exec();
    ipc.shutdown();
    std::cout << "stop_accepted=" << stop_accepted << " stop_results=" << stop_results
              << " late_chunks=" << late_chunks << " terminal_received=" << terminal_received << std::endl;
    const bool expect_terminal = std::string_view(argv[2]) == "terminal";
    return stop_accepted && stop_results == 1 && late_chunks == 0 && terminal_received == expect_terminal ? 0 : 1;
}
