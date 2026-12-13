#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>

#include "telemetry.h"

namespace {

constexpr int MAX_CLIENTS = 32;
std::atomic<int> clients{0};

bool send_all(SOCKET s, const std::string &data) {
    for (size_t sent = 0; sent < data.size(); ) {
        int n = send(s, data.data() + sent, int(data.size() - sent), 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

void send_reply(SOCKET s, const char *status, const char *type, const std::string &body) {
    send_all(s, std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
                    "\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + body);
}

// Reads include=players,objects,score.
std::string chosen_state(const std::string &query, const char *standard) {
    size_t at = query.find("include=");
    std::string list = "," + (at == std::string::npos ? standard : query.substr(at + 8, query.find('&', at) - at - 8)) + ",";
    auto has = [&](const char *name) { return list.find(std::string(",") + name + ",") != std::string::npos; };
    return Telemetry::state_json(has("players"), has("objects"), has("score"));
}

void send_stream(SOCKET s, const std::string &query) {
    if (!send_all(s, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n")) return;
    long seen = -1;
    do {
        seen = Telemetry::wait_update(seen, 2000);
    } while (send_all(s, "data: " + chosen_state(query, "players") + "\n\n"));
}

// Covers home networks and this machine.
bool address_private(unsigned long ip) {
    return ip >> 24 == 127 || ip >> 24 == 10 || ip >> 20 == 0xAC1 || ip >> 16 == 0xC0A8 || ip >> 16 == 0xA9FE || ip >> 22 == 0x191;
}

bool local_only() {
    char setting[8] = "";
    GetEnvironmentVariableA("OPENTS_TELEMETRY_LAN", setting, sizeof setting);
    return setting[0] == '0';
}

// Public websites cannot use these names.
bool name_allowed(const std::string &host) {
    if (host.find('.') == std::string::npos) return !host.empty();
    for (const char *suffix : {".local", ".lan", ".home.arpa", ".internal", ".fritz.box"})
        if (host.ends_with(suffix)) return true;
    return false;
}

// Stops websites using DNS rebinding.
bool host_allowed(const std::string &request) {
    std::string lower;
    for (char c : request) lower += char(tolower(static_cast<unsigned char>(c)));
    size_t at = lower.find("\r\nhost:");
    if (at == std::string::npos) return false;
    at = lower.find_first_not_of(" \t", at + 7);
    std::string host = lower.substr(at, lower.find_first_of(":\r", at) - at);
    if (name_allowed(host)) return true;
    in_addr ip{};
    return inet_pton(AF_INET, host.c_str(), &ip) == 1 && address_private(ntohl(ip.s_addr));
}

void handle_request(SOCKET s) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
        int n = recv(s, buffer, sizeof buffer, 0);
        if (n <= 0) return;
        request.append(buffer, n);
    }
    if (request.compare(0, 4, "GET ") != 0) return send_reply(s, "405 Method Not Allowed", "text/plain", "Use GET.\n");
    if (!host_allowed(request)) return send_reply(s, "403 Forbidden", "text/plain", "Use the IP address.\n");

    std::string path = request.substr(4, request.find(' ', 4) - 4);
    size_t mark = path.find('?');
    std::string query = mark == std::string::npos ? "" : path.substr(mark + 1);
    path = path.substr(0, mark);

    const char *json = "application/json; charset=utf-8";
    if (path == "/") return send_reply(s, "200 OK", "text/html; charset=utf-8", std::string(DASHBOARD, DASHBOARD_SIZE));
    if (path == "/health") return send_reply(s, "200 OK", json, Telemetry::health_json());
    if (path == "/state") return send_reply(s, "200 OK", json, chosen_state(query, "players,objects,score"));
    if (path == "/players") return send_reply(s, "200 OK", json, chosen_state(query, "players"));
    if (path == "/score") return send_reply(s, "200 OK", json, chosen_state(query, "score"));
    if (path == "/types") return send_reply(s, "200 OK", json, Telemetry::types_json());
    if (path == "/map") return send_reply(s, "200 OK", json, Telemetry::map_json());
    if (path == "/objects") return send_reply(s, "200 OK", json, Telemetry::objects_json());
    if (path == "/history") return send_reply(s, "200 OK", json, Telemetry::history_json());
    if (path == "/events") {
        long since = query.compare(0, 6, "since=") == 0 ? atol(query.c_str() + 6) : 0;
        return send_reply(s, "200 OK", json, Telemetry::events_json(since));
    }
    if (path == "/stream") return send_stream(s, query);
    send_reply(s, "404 Not Found", "text/plain", "Unknown path.\n");
}

void handle_client(SOCKET s) {
    DWORD timeout = 5000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char *>(&timeout), sizeof timeout);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char *>(&timeout), sizeof timeout);
    try {
        handle_request(s);
    } catch (...) {
    }
    shutdown(s, SD_SEND);
    closesocket(s);
    clients--;
}

}  // namespace

void serve_http(unsigned short port) {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return;
    SOCKET server = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(local_only() ? INADDR_LOOPBACK : INADDR_ANY);
    if (bind(server, reinterpret_cast<sockaddr *>(&address), sizeof address) || listen(server, 8)) {
        OutputDebugStringA("Telemetry: port is in use.\n");
        closesocket(server);
        return;
    }
    for (;;) {
        sockaddr_in peer{};
        int size = sizeof peer;
        SOCKET client = accept(server, reinterpret_cast<sockaddr *>(&peer), &size);
        if (client == INVALID_SOCKET) {
            Sleep(100);
            continue;
        }
        if (!address_private(ntohl(peer.sin_addr.s_addr))) {
            closesocket(client);
            continue;
        }
        if (++clients > MAX_CLIENTS) {
            clients--;
            closesocket(client);
            continue;
        }
        std::thread(handle_client, client).detach();
    }
}
