#pragma once

#include <string>

// Latest game data, shared between threads.
namespace Telemetry {
constexpr int VERSION = 1;

bool install_hook();
bool hook_ready();

std::string state_json(bool with_objects);
std::string objects_json();
std::string history_json();
std::string events_json(long since);
std::string health_json();

// Waits for news; returns its number.
long wait_update(long seen, int timeout_ms);
}

void serve_http(unsigned short port);
extern const char DASHBOARD[];
extern const unsigned DASHBOARD_SIZE;
