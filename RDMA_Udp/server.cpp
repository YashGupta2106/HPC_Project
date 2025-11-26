#include "common.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <iostream>
#include <thread>
#include <vector>
#include <cstring>

static const int LISTEN_PORT = 5000;

void handle_connection(int client_fd) {
    Handshake hs;
    if (recv(client_fd, &hs, sizeof(hs), MSG_WAITALL) != sizeof(hs)) {
        close(client_fd);
        return;
    }

    uint64_t total_bytes = 0;
    uint64_t received_chunks = 0;
    std::vector<char> buf(hs.chunk_size);
    uint32_t signaled = hs.signaled_ratio;

    while (total_bytes < hs.total_size) {
        ssize_t n = recv(client_fd, buf.data(), buf.size(), 0);
        if (n <= 0) break;

        total_bytes += n;
        uint64_t newly_completed = (total_bytes / hs.chunk_size) - received_chunks;

        for (uint64_t i = 0; i < newly_completed; i++) {
            uint64_t chunk_id = received_chunks + i;
            if (((chunk_id + 1) % signaled) == 0 || total_bytes >= hs.total_size) {
                Ack ack{chunk_id};
                send(client_fd, &ack, sizeof(ack), 0);
            }
        }
        received_chunks += newly_completed;
    }

    // Ensure final ACK
    if (received_chunks > 0) {
        Ack ack{received_chunks - 1};
        send(client_fd, &ack, sizeof(ack), 0);
    }
    close(client_fd);
}

int main(int argc, char** argv) {
    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(LISTEN_PORT);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind failed");
        return 1;
    }
    listen(listen_fd, 10);

    std::cout << "Server listening on port " << LISTEN_PORT << "\n";

    while (true) {
        sockaddr_in cli{};
        socklen_t len = sizeof(cli);
        int fd = accept(listen_fd, (sockaddr*)&cli, &len);
        if (fd >= 0) std::thread(handle_connection, fd).detach();
    }
}