#include "common.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <thread>
#include <vector>
#include <atomic>
#include <mutex>

using namespace std;

static atomic<unsigned long long> g_total_bytes{0};
static mutex g_log_mutex;

void handle_client(int client_fd, int client_id) {
    const size_t BUF_SIZE = 4 * 1024 * 1024; // 4 MB
    vector<char> buffer(BUF_SIZE);

    unsigned long long local_bytes = 0;
    while (true) {
        ssize_t n = recv(client_fd, buffer.data(), buffer.size(), 0);
        if (n > 0) {
            local_bytes += static_cast<unsigned long long>(n);
        } else if (n == 0) {
            break; // client closed
        } else {
            perror("recv");
            break;
        }
    }

    close(client_fd);
    g_total_bytes.fetch_add(local_bytes, memory_order_relaxed);

    lock_guard<mutex> lock(g_log_mutex);
    cerr << "[Server] Client " << client_id
         << " disconnected, bytes received: " << local_bytes << endl;
}

int main(int argc, char** argv) {
    int port = 5001;
    if (argc >= 2) {
        port = stoi(argv[1]);
    }

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(listen_fd);
        return 1;
    }

    if (listen(listen_fd, 128) < 0) {
        perror("listen");
        close(listen_fd);
        return 1;
    }

    cout << "[Server] Listening on port " << port << endl;

    int client_id = 0;
    while (true) {
        sockaddr_in cli_addr{};
        socklen_t cli_len = sizeof(cli_addr);
        int conn_fd = accept(listen_fd, (sockaddr*)&cli_addr, &cli_len);
        if (conn_fd < 0) {
            perror("accept");
            continue;
        }

        client_id++;
        {
            lock_guard<mutex> lock(g_log_mutex);
            cerr << "[Server] Accepted client " << client_id << endl;
        }

        thread t(handle_client, conn_fd, client_id);
        t.detach(); // server stays alive; script will kill it when done
    }

    // We never actually reach here under normal benchmark orchestration
    close(listen_fd);
    return 0;
}
