#pragma once

#include "blockbum/rpc/rpc_server.hpp"
#include <atomic>
#include <cctype>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace blockbum::rpc {

/// Minimal loopback-bound HTTP/1.1 listener forwarding REST & JSON-RPC requests to RpcServer.
class RpcHttpServer {
public:
    explicit RpcHttpServer(std::shared_ptr<RpcServer> server)
        : server_(std::move(server)) {
#if defined(_WIN32)
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    }

    ~RpcHttpServer() {
        stop();
#if defined(_WIN32)
        WSACleanup();
#endif
    }

    bool start(uint16_t port, bool loopback_only = true) {
        if (running_.load() || !server_) return false;

        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ == kInvalidSock) return false;

        int opt = 1;
#if defined(_WIN32)
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));
#else
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#endif

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        addr.sin_addr.s_addr = loopback_only ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);

        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == kSockErr ||
            ::listen(listen_fd_, 16) == kSockErr) {
            close_sock(listen_fd_);
            listen_fd_ = kInvalidSock;
            return false;
        }

        running_.store(true);
        accept_thread_ = std::thread(&RpcHttpServer::accept_loop, this, listen_fd_);
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) return;
        sock_t lfd = listen_fd_;
        listen_fd_ = kInvalidSock;
        if (lfd != kInvalidSock) {
            shutdown_sock(lfd);
        }
        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
        if (lfd != kInvalidSock) {
            close_sock(lfd);
        }
    }

    [[nodiscard]] bool is_running() const noexcept { return running_.load(); }

private:
#if defined(_WIN32)
    using sock_t = SOCKET;
    static constexpr sock_t kInvalidSock = INVALID_SOCKET;
    static constexpr int kSockErr = SOCKET_ERROR;
    static void shutdown_sock(sock_t s) noexcept { ::shutdown(s, SD_BOTH); }
    static void close_sock(sock_t s) { ::closesocket(s); }
#else
    using sock_t = int;
    static constexpr sock_t kInvalidSock = -1;
    static constexpr int kSockErr = -1;
    static void shutdown_sock(sock_t s) noexcept { ::shutdown(s, SHUT_RDWR); }
    static void close_sock(sock_t s) { ::close(s); }
#endif

    void accept_loop(sock_t lfd) {
        while (running_.load()) {
#if defined(_WIN32)
            WSAPOLLFD pfd{};
            pfd.fd = lfd;
            pfd.events = POLLRDNORM;
            int prc = ::WSAPoll(&pfd, 1, 50);
#else
            pollfd pfd{};
            pfd.fd = lfd;
            pfd.events = POLLIN;
            int prc = ::poll(&pfd, 1, 50);
#endif
            if (!running_.load()) break;
            if (prc <= 0) continue;

            sockaddr_in peer{};
#if defined(_WIN32)
            int plen = sizeof(peer);
#else
            socklen_t plen = sizeof(peer);
#endif
            sock_t client = ::accept(lfd, reinterpret_cast<sockaddr*>(&peer), &plen);
            if (client == kInvalidSock) {
                continue;
            }
#if defined(_WIN32)
            DWORD rcv_ms = 5000;
            ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&rcv_ms), sizeof(rcv_ms));
#else
            timeval tv{};
            tv.tv_sec = 5;
            tv.tv_usec = 0;
            ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
            handle_connection(client, peer);
            close_sock(client);
        }
    }

    void handle_connection(sock_t client, const sockaddr_in& peer) {
        char ipbuf[64]{};
        ::inet_ntop(AF_INET, &peer.sin_addr, ipbuf, sizeof(ipbuf));
        std::string client_ip(ipbuf);

        std::string raw;
        raw.reserve(4096);
        char buf[2048]{};
        constexpr size_t kMaxHttpRequestBytes = 4ULL * 1024ULL * 1024ULL;
        size_t header_end = std::string::npos;
        size_t content_length = 0;

        while (raw.size() < kMaxHttpRequestBytes) {
            auto n = ::recv(client, buf, sizeof(buf), 0);
            if (n <= 0) break;
            raw.append(buf, static_cast<size_t>(n));
            if (header_end == std::string::npos) {
                header_end = raw.find("\r\n\r\n");
                if (header_end != std::string::npos) {
                    content_length = parse_content_length(raw.substr(0, header_end));
                    if (content_length > kMaxHttpRequestBytes) {
                        send_http(client, {413, "application/json", "{\"error\":\"Payload too large\"}"});
                        return;
                    }
                }
            }
            if (header_end != std::string::npos && raw.size() >= header_end + 4 + content_length) {
                break;
            }
        }

        if (header_end == std::string::npos) {
            return;
        }

        std::string header_block = raw.substr(0, header_end);
        std::string body = (raw.size() >= header_end + 4 + content_length)
            ? raw.substr(header_end + 4, content_length)
            : raw.substr(header_end + 4);

        size_t line_end = header_block.find("\r\n");
        std::string req_line = (line_end == std::string::npos) ? header_block : header_block.substr(0, line_end);
        std::istringstream ls(req_line);
        std::string method, path;
        ls >> method >> path;
        if (method.empty() || path.empty()) {
            send_http(client, {400, "application/json", "{\"error\":\"Malformed HTTP request\"}"});
            return;
        }

        std::string token = parse_bearer_token(header_block);
        if (!server_->is_authorized(token)) {
            send_http(client, {401, "application/json", "{\"error\":\"Unauthorized RPC request\"}"});
            return;
        }

        auto resp = server_->handle_http_request(method, path, body, client_ip);
        send_http(client, resp);
    }

    static size_t parse_content_length(const std::string& headers) {
        std::string lower = headers;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        auto pos = lower.find("content-length:");
        if (pos == std::string::npos) return 0;
        pos += 15;
        while (pos < lower.size() && (lower[pos] == ' ' || lower[pos] == '\t')) ++pos;
        size_t end = pos;
        while (end < lower.size() && std::isdigit(static_cast<unsigned char>(lower[end]))) ++end;
        if (end == pos) return 0;
        try {
            return std::stoull(lower.substr(pos, end - pos));
        } catch (...) {
            return 0;
        }
    }

    static std::string parse_bearer_token(const std::string& headers) {
        std::istringstream hs(headers);
        std::string line;
        while (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string lower = line;
            for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (lower.rfind("authorization:", 0) == 0) {
                std::string val = line.substr(14);
                size_t first = val.find_first_not_of(" \t");
                if (first == std::string::npos) return "";
                val = val.substr(first);
                if (val.rfind("Bearer ", 0) == 0 || val.rfind("bearer ", 0) == 0) {
                    return val.substr(7);
                }
                return val;
            }
            if (lower.rfind("x-blockbum-token:", 0) == 0) {
                std::string val = line.substr(17);
                size_t first = val.find_first_not_of(" \t");
                return (first == std::string::npos) ? "" : val.substr(first);
            }
        }
        return "";
    }

    static void send_http(sock_t client, const HttpResponse& resp) {
        std::ostringstream out;
        out << "HTTP/1.1 " << resp.status_code << (resp.status_code == 200 ? " OK" : " Error") << "\r\n"
            << "Content-Type: " << resp.content_type << "\r\n"
            << "Content-Length: " << resp.body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << resp.body;
        std::string pkt = out.str();
        size_t sent = 0;
        while (sent < pkt.size()) {
#if defined(_WIN32)
            auto n = ::send(client, pkt.data() + sent, static_cast<int>(pkt.size() - sent), 0);
#else
            auto n = ::send(client, pkt.data() + sent, pkt.size() - sent, 0);
#endif
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    std::shared_ptr<RpcServer> server_;
    std::atomic<bool> running_{false};
    sock_t listen_fd_{kInvalidSock};
    std::thread accept_thread_;
};

} // namespace blockbum::rpc
