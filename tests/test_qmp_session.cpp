#include "src/runtime/qmp_session.h"
#include <iostream>
#include <cassert>
#include <thread>
#include <chrono>
#include <cstring>
#include <atomic>

#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
using SOCKET = int;
#define closesocket close
#endif

using namespace emulator::runtime;

static const uint16_t MOCK_QMP_PORT = 14444;

void RunMockQmpServer(std::atomic<bool>& server_ready, std::atomic<bool>& server_done) {
#if defined(_WIN32) || defined(_WIN64)
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    SOCKET listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    assert(listen_sock != INVALID_SOCKET);

    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(MOCK_QMP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    int bind_res = bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    assert(bind_res != SOCKET_ERROR);

    listen(listen_sock, 1);
    server_ready.store(true);

    sockaddr_in client_addr{};
    int client_len = sizeof(client_addr);
    SOCKET client_sock = accept(listen_sock, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
    assert(client_sock != INVALID_SOCKET);

    // 1. Send QMP Greeting Banner
    std::string greeting = "{\"QMP\": {\"version\": {\"qemu\": {\"micro\": 0, \"minor\": 2, \"major\": 8}}, \"capabilities\": [\"oob\"]}}\r\n";
    send(client_sock, greeting.c_str(), static_cast<int>(greeting.size()), 0);

    // Helper to receive one line from client
    auto receive_client_line = [&]() -> std::string {
        std::string line;
        char c;
        while (recv(client_sock, &c, 1, 0) > 0) {
            if (c == '\n') break;
            if (c != '\r') line.push_back(c);
        }
        return line;
    };

    // 2. Expect qmp_capabilities command
    std::string l1 = receive_client_line();
    assert(l1.find("qmp_capabilities") != std::string::npos);
    std::string cap_reply = "{\"return\": {}}\r\n";
    send(client_sock, cap_reply.c_str(), static_cast<int>(cap_reply.size()), 0);

    // 3. Expect pmemsave command
    std::string l2 = receive_client_line();
    assert(l2.find("pmemsave") != std::string::npos);
    assert(l2.find("4968153088") != std::string::npos); // 0x128200000 in decimal
    assert(l2.find("10313728") != std::string::npos);
    assert(l2.find("scratch/test_pmemsave.bin") != std::string::npos);
    std::string pmem_reply = "{\"return\": {}}\r\n";
    send(client_sock, pmem_reply.c_str(), static_cast<int>(pmem_reply.size()), 0);

    // 4. Expect query-status command (with an intervening asynchronous event)
    std::string l3 = receive_client_line();
    assert(l3.find("query-status") != std::string::npos);
    std::string async_event = "{\"event\": \"RESUME\", \"timestamp\": {\"seconds\": 1700000000, \"microseconds\": 0}}\r\n";
    send(client_sock, async_event.c_str(), static_cast<int>(async_event.size()), 0);
    std::string status_reply = "{\"return\": {\"running\": true, \"singlestep\": false, \"status\": \"running\"}}\r\n";
    send(client_sock, status_reply.c_str(), static_cast<int>(status_reply.size()), 0);

    // 5. Expect stop command
    std::string l4 = receive_client_line();
    assert(l4.find("stop") != std::string::npos);
    std::string stop_reply = "{\"return\": {}}\r\n";
    send(client_sock, stop_reply.c_str(), static_cast<int>(stop_reply.size()), 0);

    // 6. Expect cont command
    std::string l5 = receive_client_line();
    assert(l5.find("cont") != std::string::npos);
    std::string cont_reply = "{\"return\": {}}\r\n";
    send(client_sock, cont_reply.c_str(), static_cast<int>(cont_reply.size()), 0);

    closesocket(client_sock);
    closesocket(listen_sock);
    server_done.store(true);
}

int main() {
    std::cout << "================================================================================\n";
    std::cout << "PHASE 8.2 UNIT TESTS: QmpSession Protocol & Capabilities Verification\n";
    std::cout << "================================================================================\n\n";

    // 1. Lifecycle and initial parameters
    std::cout << "[1] Validating QmpSession initial parameters...\n";
    QmpSession session;
    assert(!session.IsConnected());
    assert(session.GetHost() == "127.0.0.1");
    assert(session.GetPort() == 4444);
    std::cout << "    [PASS] Default state verified.\n";

    // 2. Start Mock QMP Server
    std::cout << "\n[2] Launching Mock QMP Server on port " << MOCK_QMP_PORT << "...\n";
    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_done{false};
    std::thread server_thread(RunMockQmpServer, std::ref(server_ready), std::ref(server_done));

    while (!server_ready.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::cout << "    Mock QMP Server listening: OK\n";

    // 3. Connect and negotiate capabilities
    std::cout << "\n[3] Connecting and negotiating QMP capabilities...\n";
    bool conn_ok = session.Connect("127.0.0.1", MOCK_QMP_PORT, 2000);
    assert(conn_ok);
    assert(session.IsConnected());
    std::cout << "    [PASS] Connected & negotiated capabilities with Mock QMP Server.\n";

    // 4. Test PmemSave execution & path sanitization
    std::cout << "\n[4] Testing PmemSave (GPA 0x128200000, 10,313,728 bytes)...\n";
    // Pass Windows-style path with backslashes to verify sanitization
    bool pmem_ok = session.PmemSave(0x128200000ULL, 10313728, "scratch\\test_pmemsave.bin", 2000);
    assert(pmem_ok);
    std::cout << "    [PASS] PmemSave command executed and verified successfully.\n";

    // 5. Test QueryStatus with asynchronous event skip
    std::cout << "\n[5] Testing QueryStatus with intervening async event handling...\n";
    auto qs = session.QueryStatus(2000);
    assert(qs.valid);
    assert(qs.running);
    assert(!qs.singlestep);
    assert(qs.status == "running");
    std::cout << "    Status parsed: running=" << (qs.running ? "true" : "false")
              << ", status='" << qs.status << "'\n";
    std::cout << "    [PASS] QueryStatus verified with async event skip.\n";

    // 6. Test Stop and Cont execution
    std::cout << "\n[6] Testing Stop and Cont execution...\n";
    bool stop_ok = session.Stop(2000);
    assert(stop_ok);
    std::cout << "    Stop: OK\n";
    bool cont_ok = session.Cont(2000);
    assert(cont_ok);
    std::cout << "    Cont: OK\n";
    std::cout << "    [PASS] Stop and Cont verified.\n";

    // 7. Disconnection and server cleanup
    std::cout << "\n[7] Testing Disconnect and teardown...\n";
    session.Disconnect();
    assert(!session.IsConnected());
    server_thread.join();
    assert(server_done.load());
    std::cout << "    [PASS] Clean teardown verified.\n";

    std::cout << "\n================================================================================\n";
    std::cout << "PHASE 8.2 VERDICT: QmpSession unit tests PASSED (100% SUCCESS)!\n";
    std::cout << "================================================================================\n";

    return 0;
}
