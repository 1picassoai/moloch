#pragma once
// tiered_http.hpp — Unified HTTP + Web UI + Live Prefill HUD + OpenAI /v1/chat/completions Server
// Declaration-only header shared by ALL OROCHI tiered MoE engines (zero socket/UI/engine includes).
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace orochi {

struct TieredHttpAdapter {
    std::string host = "0.0.0.0";
    int port = 8080;
    std::string mlabel;
    std::string chat_id = "chatcmpl-orochi";
    std::string health_json;
    uint64_t size_bytes = 0;
    int max_ctx = 32768;
    double vram_gib = 0.0;
    double total_vram_gib = 0.0;
    bool dspark_active = false;
    bool engram_active = false;
    bool student_active = false;
    std::string student_label;
    double student_vram_gib = 0.0;
    std::function<std::string(const std::vector<std::pair<std::string, std::string>>&, bool)> format_msgs;
    std::function<void(float)> set_temp;
    std::function<void()> reset_state;
    std::function<std::string(const std::string&, int,
        std::function<bool(const std::string&, int, double)>,
        std::function<bool(int, int)>,
        double&, double&, int&, int*, bool*)> generate_stream;
    std::function<std::string(const std::vector<std::pair<std::string, std::string>>&, bool)> student_format_msgs;
    std::function<void(float)> student_set_temp;
    std::function<void()> student_reset_state;
    std::function<std::string(const std::string&, int,
        std::function<bool(const std::string&, int, double)>,
        std::function<bool(int, int)>,
        double&, double&, int&, int*, bool*)> student_generate_stream;
};

int serve_tiered_http(const TieredHttpAdapter& H);

} // namespace orochi
