// tiered_http.cpp — MOLOCH v0.1 · AI-on-SoC Unified HTTP + Web UI + Live Prefill HUD + OpenAI /v1/chat/completions Server
// Also owns the single definition of OROCHI_CHAT_UI_HTML so UI edits recompile in ~1s.
#include "tiered_http.hpp"
#include "http_common.hpp"
#include "chat_format.hpp"
#include "../chat_ui.hpp"
#include "../moloch/actor_fabric.hpp"
#include "../moloch/compiler_actor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace orochi {

namespace {

std::string build_moloch_json(const orochi::moloch::CompileReport& rep,
                              const orochi::moloch::ActorFabric& fabric,
                              const std::string& teacher_review = "",
                              double student_tps = 0.0) {
    std::string out;
    out.reserve(640 + rep.diagnostics.size() + teacher_review.size());
    char numbuf[64];
    std::snprintf(numbuf, sizeof(numbuf), "%.1f", rep.elapsed_ms);

    out += "{\"has_code\":";
    out += rep.has_code ? "true" : "false";
    out += ",\"verified\":";
    out += rep.verified ? "true" : "false";
    out += ",\"repaired\":";
    out += rep.repaired ? "true" : "false";
    out += ",\"compiler\":\"";
    out += json_escape(rep.compiler);
    out += "\",\"compile_exit\":";
    out += std::to_string(rep.compile_exit);
    out += ",\"run_exit\":";
    out += std::to_string(rep.run_exit);
    out += ",\"elapsed_ms\":";
    out += numbuf;
    if (student_tps > 0.0) {
        char sbuf[32];
        std::snprintf(sbuf, sizeof(sbuf), "%.1f", student_tps);
        out += ",\"student_tps\":";
        out += sbuf;
    }
    out += ",\"files\":[";
    for (size_t i = 0; i < rep.files.size(); ++i) {
        if (i > 0) out.push_back(',');
        out.push_back('"');
        out += json_escape(rep.files[i]);
        out.push_back('"');
    }
    out += "],\"diagnostics\":\"";
    out += json_escape(rep.diagnostics);
    if (!teacher_review.empty()) {
        out += "\",\"teacher_review\":\"";
        out += json_escape(teacher_review);
    }
    out += "\",\"actors\":";
    out += fabric.trace_json();
    out.push_back('}');
    return out;
}

struct RepeatLoopGuard {
    std::string buf;
    std::vector<std::string> recent_lines;
    size_t scan_pos = 0;

    bool feed(const std::string& piece) {
        buf += piece;
        if (buf.size() > 65536) {
            size_t drop = buf.size() - 32768;
            buf.erase(0, drop);
            scan_pos = (scan_pos > drop) ? (scan_pos - drop) : 0;
        }
        size_t nl;
        while ((nl = buf.find('\n', scan_pos)) != std::string::npos) {
            std::string line = buf.substr(scan_pos, nl - scan_pos);
            scan_pos = nl + 1;
            size_t a = line.find_first_not_of(" \t\r");
            if (a != std::string::npos) {
                size_t b = line.find_last_not_of(" \t\r");
                std::string t = line.substr(a, b - a + 1);
                if (t.size() >= 24) {
                    recent_lines.push_back(t);
                    if (recent_lines.size() > 28) recent_lines.erase(recent_lines.begin());
                    int same = 0;
                    for (const auto& prev : recent_lines) if (prev == t) ++same;
                    if (same >= 6) return true;
                }
            }
        }
        // Also detect 3x exact back-to-back repeated tail blocks (e.g. 120..400 chars)
        for (size_t blen : {size_t(120), size_t(200), size_t(320)}) {
            if (buf.size() >= blen * 3) {
                size_t n = buf.size();
                if (buf.compare(n - blen, blen, buf, n - blen * 2, blen) == 0 &&
                    buf.compare(n - blen, blen, buf, n - blen * 3, blen) == 0) {
                    return true;
                }
            }
        }
        return false;
    }
};

std::string build_teacher_review_prompt(const std::string& orig_user_prompt,
                                        const std::string& student_code,
                                        const orochi::moloch::CompileReport& rep) {
    std::string code_snip = student_code;
    if (code_snip.size() > 6500) {
        code_snip = code_snip.substr(0, 3200) + "\n...[middle omitted for fast review]...\n" + code_snip.substr(code_snip.size() - 3200);
    }
    std::string p;
    p.reserve(orig_user_prompt.size() + code_snip.size() + rep.diagnostics.size() + 1024);
    p += "You are BigBrain (763B Teacher) reviewing code written by TinyBrain (fast Student coder) plus real CompilerActor verification results.\n";
    p += "Be concise (under 180 words). Do NOT rewrite the full codebase — ONLY tell the Student what is right, what is wrong, and the exact targeted fixes.\n\n";
    p += "Original User Request:\n" + orig_user_prompt + "\n\n";
    p += "CompilerActor Result:\n";
    p += "- Compiler: " + (rep.compiler.empty() ? std::string("none") : rep.compiler) + "\n";
    p += "- Compile exit: " + std::to_string(rep.compile_exit) + "\n";
    p += "- Run exit: " + std::to_string(rep.run_exit) + "\n";
    p += "- Verified: " + std::string(rep.verified ? "PASS" : "FAIL") + "\n";
    if (!rep.diagnostics.empty()) {
        p += "- Diagnostics:\n" + rep.diagnostics + "\n";
    }
    p += "\nStudent Code:\n" + code_snip + "\n\n";
    p += "Respond in this exact compact format:\n";
    p += "RIGHT: <1-2 bullet points on what the Student got right>\n";
    p += "WRONG: <exact compiler/runtime bugs or missing spec requirements, or None>\n";
    p += "FIX: <concrete line-level fixes for the Student, or None>\n";
    p += "VERDICT: PASS or FIX\n";
    return p;
}

bool teacher_wants_fix(const std::string& review) {
    std::string up = review;
    for (char& c : up) if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    size_t vp = up.rfind("VERDICT:");
    if (vp != std::string::npos) {
        std::string tail = up.substr(vp + 8, 24);
        if (tail.find("FIX") != std::string::npos) return true;
        if (tail.find("PASS") != std::string::npos) return false;
    }
    return false;
}

std::string build_student_rectify_prompt(const std::string& orig_user_prompt,
                                         const std::string& student_code,
                                         const orochi::moloch::CompileReport& rep,
                                         const std::string& teacher_review) {
    std::string p = orochi::moloch::build_repair_prompt(orig_user_prompt, student_code, rep);
    if (!teacher_review.empty()) {
        p += "\nBigBrain (763B Teacher) Review:\n" + teacher_review + "\n";
    }
    p += "\nApply ONLY the needed fixes cleanly. Output complete, clean, runnable files with exact markdown filename headers and zero repeated blocks or placeholders.\n";
    return p;
}

std::string extract_last_user_prompt(const std::vector<std::pair<std::string, std::string>>& msgs) {
    for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) {
        if (it->first == "user" && !it->second.empty()) return it->second;
    }
    return {};
}

std::string extract_verify_payload(const std::string& body, int& timeout_sec) {
    timeout_sec = 6;
    size_t first = body.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    if (body[first] == '{') {
        size_t tp = body.find("\"timeout\"", first);
        if (tp != std::string::npos) {
            size_t tc = body.find(':', tp + 9);
            if (tc != std::string::npos) {
                int tv = std::atoi(body.c_str() + tc + 1);
                if (tv >= 1 && tv <= 30) timeout_sec = tv;
            }
        }
        for (const char* key : {"\"text\"", "\"code\"", "\"markdown\"", "\"content\""}) {
            size_t kp = body.find(key, first);
            if (kp == std::string::npos) continue;
            size_t kc = body.find(':', kp + std::strlen(key));
            if (kc == std::string::npos) continue;
            size_t kq = body.find_first_not_of(" \t\r\n", kc + 1);
            if (kq == std::string::npos || body[kq] != '"') continue;
            std::string extracted;
            if (BpeTokenizer::parse_json_str(body, kq, extracted)) {
                return extracted;
            }
        }
    }
    return body;
}

} // namespace

int serve_tiered_http(const TieredHttpAdapter& H) {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    oro_sock_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == ORO_INVALID_SOCK) {
        std::fprintf(stderr, "[OROCHI ERR] Failed to create listen socket\n");
        return 1;
    }
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)H.port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(srv, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(srv, 16) != 0) {
        std::fprintf(stderr, "[OROCHI ERR] Failed to bind port %d\n", H.port);
        oro_close_sock(srv);
        return 1;
    }
    std::printf("[MOLOCH v0.1 · AI-on-SoC] Live on http://%s:%d (%s · %.2f/%.2f GiB VRAM · 0%% CUDA)\n",
                H.host.c_str(), H.port, H.mlabel.c_str(), H.vram_gib, H.total_vram_gib);
    std::fflush(stdout);

    BgJobState bg;
    orochi::moloch::ActorFabric fabric;
    fabric.activate(orochi::moloch::ActorKind::MemoryFabric);
    if (H.dspark_active) fabric.activate(orochi::moloch::ActorKind::TinyBrain);

    double bg_pf_tps = 0.0;
    auto bg_t_start = std::chrono::steady_clock::now();
    std::thread worker;

    auto parse_req_temp = [](const std::string& b, float def_t) -> float {
        size_t tp = b.find("\"temperature\"");
        if (tp != std::string::npos) {
            size_t cp = b.find(':', tp);
            if (cp != std::string::npos) {
                float v = std::strtof(b.c_str() + cp + 1, nullptr);
                if (v >= 0.0f && v <= 2.0f) return v;
            }
        }
        return def_t;
    };
    auto parse_req_bool = [](const std::string& b, const char* key, bool def_v) -> bool {
        size_t p = b.find(key);
        if (p == std::string::npos) return def_v;
        size_t c = b.find(':', p + std::strlen(key));
        if (c == std::string::npos) return def_v;
        size_t v = b.find_first_not_of(" \t\r\n", c + 1);
        if (v == std::string::npos) return def_v;
        if (b.compare(v, 4, "true") == 0) return true;
        if (b.compare(v, 5, "false") == 0) return false;
        return def_v;
    };
    auto parse_req_think = [&](const std::string& b) -> bool {
        for (const char* k : {"\"think\"", "\"thinking\"", "\"enable_thinking\""}) {
            if (b.find(k) != std::string::npos) return parse_req_bool(b, k, false);
        }
        return false;
    };
    auto parse_max_tokens = [&](const std::string& b) -> int {
        int mt = H.max_ctx;
        size_t mp = b.find("\"max_tokens\"");
        if (mp == std::string::npos) mp = b.find("\"max_completion_tokens\"");
        if (mp != std::string::npos) {
            size_t cp = b.find(':', mp);
            if (cp != std::string::npos) mt = std::max(16, std::min(H.max_ctx, std::atoi(b.c_str() + cp + 1)));
        }
        return mt;
    };
    auto make_repair_prompt = [&](const std::string& orig_user_prompt,
                                  const std::string& broken_code,
                                  const orochi::moloch::CompileReport& rep) -> std::string {
        std::string repair_user = orochi::moloch::build_repair_prompt(orig_user_prompt, broken_code, rep);
        std::vector<std::pair<std::string, std::string>> rmsgs = {
            {"system", "You are MOLOCH CompilerActor auto-repair. Fix all compiler and runtime errors cleanly. Output complete, valid, runnable code files with zero duplicate headers, zero placeholders, and zero extra commentary."},
            {"user", repair_user}
        };
        return H.format_msgs(rmsgs, false);
    };
    auto record_memory_turn = [&]() {
        char mbuf[128];
        std::snprintf(mbuf, sizeof(mbuf), "VRAM %.2f/%.2f GiB · max_ctx %d%s",
                      H.vram_gib, H.total_vram_gib, H.max_ctx,
                      H.engram_active ? " · Engram" : "");
        fabric.dispatch_turn(orochi::moloch::ActorKind::MemoryFabric, "residency", mbuf, []() {});
    };
    auto send_json = [&](oro_sock_t cfd, const std::string& body, const char* status = "200 OK") {
        std::string r = std::string("HTTP/1.1 ") + status +
            "\r\nContent-Type: application/json\r\nAccess-Control-Allow-Origin: *\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
        send_all(cfd, r.data(), r.size());
    };

    while (true) {
        oro_sock_t cfd = accept(srv, nullptr, nullptr);
        if (cfd == ORO_INVALID_SOCK) continue;
        std::string req;
        char buf[8192];
        size_t hdr_end = std::string::npos;
        while (hdr_end == std::string::npos && req.size() < 65536) {
            ssize_t n = recv(cfd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, (size_t)n);
            hdr_end = req.find("\r\n\r\n");
        }
        if (req.empty()) { oro_close_sock(cfd); continue; }
        std::string body;
        if (hdr_end != std::string::npos) {
            std::string hdrs_low = req.substr(0, hdr_end);
            for (char& ch : hdrs_low) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
            size_t clp = hdrs_low.find("content-length:");
            if (clp != std::string::npos) {
                size_t cl = (size_t)std::strtoull(hdrs_low.c_str() + clp + 15, nullptr, 10);
                while (req.size() < hdr_end + 4 + cl) {
                    ssize_t m = recv(cfd, buf, sizeof(buf), 0);
                    if (m <= 0) break;
                    req.append(buf, (size_t)m);
                }
                body = req.substr(hdr_end + 4, std::min(cl, req.size() - (hdr_end + 4)));
            } else {
                body = req.substr(hdr_end + 4);
            }
        }

        if (req.rfind("OPTIONS ", 0) == 0) {
            std::string r = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET,POST,OPTIONS\r\nAccess-Control-Allow-Headers: *\r\nConnection: close\r\n\r\n";
            send_all(cfd, r.data(), r.size());
        } else if (req.rfind("GET / ", 0) == 0 || req.rfind("GET /?", 0) == 0) {
            std::string html(OROCHI_CHAT_UI_HTML);
            std::string r = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
                std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
            send_all(cfd, r.data(), r.size());
        } else if (req.rfind("GET /health", 0) == 0) {
            send_json(cfd, H.health_json);
        } else if (req.rfind("GET /api/moloch", 0) == 0) {
            send_json(cfd, "{\"version\":\"0.1\",\"actors\":" + fabric.status_json() + ",\"trace\":" + fabric.trace_json() + "}");
        } else if (req.rfind("POST /api/verify", 0) == 0) {
            int timeout_sec = 6;
            std::string src = extract_verify_payload(body, timeout_sec);
            auto rep = fabric.dispatch_turn(orochi::moloch::ActorKind::Compiler, "verify", "standalone", [&]() {
                return orochi::moloch::verify_code_output(src, timeout_sec);
            });
            send_json(cfd, rep.to_json());
        } else if (req.rfind("GET /v1/models", 0) == 0) {
            send_json(cfd, "{\"object\":\"list\",\"data\":[{\"id\":\"" + H.mlabel + "\",\"object\":\"model\",\"owned_by\":\"orochi\"}]}");
        } else if (req.rfind("GET /api/models", 0) == 0) {
            send_json(cfd, "{\"active\":\"" + H.mlabel + "\",\"models\":[{\"name\":\"" + H.mlabel + "\",\"size_bytes\":" + std::to_string(H.size_bytes) + "}]}");
        } else if (req.rfind("GET /api/brains", 0) == 0) {
            send_json(cfd, "{\"active\":\"\",\"brains\":[]}");
        } else if (req.rfind("POST /api/brain/reset", 0) == 0) {
            bg.cancel_req.store(true);
            if (worker.joinable()) worker.join();
            fabric.dispatch_turn(orochi::moloch::ActorKind::MemoryFabric, "reset_kv", "clear KV vault", [&]() {
                H.reset_state();
            });
            send_json(cfd, "{\"ok\":true}");
        } else if (req.rfind("POST /api/stop", 0) == 0) {
            bg.cancel_req.store(true);
            send_json(cfd, "{\"ok\":true}");
        } else if (req.rfind("GET /api/poll", 0) == 0) {
            std::lock_guard<std::mutex> lk(bg.state_mu);
            double live_pf_ms = bg.pf_ms;
            double live_pf_tps = bg_pf_tps;
            double live_sec = bg.sec;
            if (bg.phase == "prefill") {
                double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bg_t_start).count();
                live_pf_ms = ms;
                live_sec = ms / 1000.0;
                if (bg.pf_done > 0 && ms > 1.0)
                    live_pf_tps = (double)bg.pf_done / (ms / 1000.0);
            }
            char jb[512];
            std::snprintf(jb, sizeof(jb),
                "{\"job_id\":%llu,\"phase\":\"%s\",\"tok\":%d,\"tps\":%.2f,\"sec\":%.3f,\"pf_ms\":%.1f,\"pf_tps\":%.1f,\"pf_done\":%d,\"pf_total\":%d,\"pf_cached\":0,\"max_ctx\":%d,\"vram_gib\":%.2f,\"text\":\"",
                (unsigned long long)bg.job_id, bg.phase.c_str(), bg.tok_count, bg.tps, live_sec,
                live_pf_ms, live_pf_tps, bg.pf_done, bg.pf_total, H.max_ctx, H.vram_gib);
            std::string resp = std::string(jb) + json_escape(bg.text) + "\",\"moloch\":" +
                (bg.moloch_json.empty() ? std::string("null") : bg.moloch_json) + "}";
            send_json(cfd, resp);
        } else if (req.rfind("POST /api/start", 0) == 0) {
            bg.cancel_req.store(true);
            if (worker.joinable()) worker.join();
            bg.cancel_req.store(false);
            auto msgs = parse_messages(body);
            std::string orig_user_prompt = extract_last_user_prompt(msgs);
            bool req_think = parse_req_think(body);
            std::string fprompt = H.format_msgs(msgs, req_think);
            bool verify_on = parse_req_bool(body, "\"verify\"", true);
            float req_temp = parse_req_temp(body, 0.2f);
            H.set_temp(req_temp);
            if (H.student_active && H.student_set_temp) H.student_set_temp(req_temp);
            int mt = parse_max_tokens(body);
            bool use_student = (H.student_active && verify_on && H.student_generate_stream && H.student_format_msgs);
            std::string student_fprompt = use_student ? H.student_format_msgs(msgs, false) : std::string();
            uint64_t jid = 0;
            {
                std::lock_guard<std::mutex> lk(bg.state_mu);
                bg.job_id++; jid = bg.job_id;
                bg_t_start = std::chrono::steady_clock::now();
                bg.phase = "prefill"; bg.tok_count = 0; bg.tps = 0; bg.sec = 0;
                bg.pf_ms = 0; bg_pf_tps = 0; bg.pf_done = 0; bg.pf_total = 0;
                bg.text.clear();
                bg.moloch_json.clear();
            }
            worker = std::thread([&, fprompt, student_fprompt, orig_user_prompt, mt, verify_on, use_student, req_temp]() {
                fabric.clear_trace();
                record_memory_turn();
                if (H.dspark_active || use_student) {
                    fabric.activate(orochi::moloch::ActorKind::TinyBrain);
                }

                double pf_tps = 0, dec_tps = 0; int gtok = 0, ptok = 0;
                double student_dec_tps = 0.0;
                bool first_tok = true;
                RepeatLoopGuard loop_guard;
                auto stream_cb = [&](const std::string& piece, int tc, double live_tps) -> bool {
                    bool looped = loop_guard.feed(piece);
                    std::lock_guard<std::mutex> lk(bg.state_mu);
                    auto now = std::chrono::steady_clock::now();
                    if (first_tok) {
                        double ms = std::chrono::duration<double, std::milli>(now - bg_t_start).count();
                        bg.pf_ms = ms;
                        if (bg.pf_total > 0) {
                            bg.pf_done = bg.pf_total;
                            if (ms > 1.0) bg_pf_tps = (double)bg.pf_total / (ms / 1000.0);
                        }
                        bg.phase = "stream";
                        first_tok = false;
                    }
                    bg.text += piece;
                    bg.tok_count = tc;
                    bg.tps = live_tps;
                    bg.sec = std::chrono::duration<double>(now - bg_t_start).count();
                    return !bg.cancel_req.load() && !looped;
                };
                auto pf_cb = [&](int pfd, int pft) -> bool {
                    std::lock_guard<std::mutex> lk(bg.state_mu);
                    bg.pf_done = pfd;
                    bg.pf_total = std::max(0, pft);
                    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - bg_t_start).count();
                    bg.pf_ms = ms;
                    if (pfd > 0 && ms > 1.0) bg_pf_tps = (double)pfd / (ms / 1000.0);
                    return !bg.cancel_req.load();
                };

                if (use_student) {
                    // STEP 1: TinyBrain (Student, 60-75 t/s) codes FIRST
                    int student_mt = std::min(mt, 6144);
                    fabric.dispatch_turn(orochi::moloch::ActorKind::TinyBrain, "code_first", H.student_label, [&]() {
                        H.student_generate_stream(student_fprompt, student_mt, stream_cb, pf_cb,
                                                  pf_tps, dec_tps, gtok, &ptok, nullptr);
                    });
                    student_dec_tps = dec_tps;
                } else {
                    fabric.dispatch_turn(orochi::moloch::ActorKind::BigBrain, "prefill+decode", H.mlabel, [&]() {
                        H.generate_stream(fprompt, mt, stream_cb, pf_cb, pf_tps, dec_tps, gtok, &ptok, nullptr);
                    });
                    if (H.dspark_active) {
                        fabric.record_trace(orochi::moloch::actor_kind_name(orochi::moloch::ActorKind::TinyBrain),
                                            "speculate", "DSpark active", 0.0, true);
                    }
                }

                std::string best_text;
                int total_tok = 0;
                {
                    std::lock_guard<std::mutex> lk(bg.state_mu);
                    auto now = std::chrono::steady_clock::now();
                    if (ptok > 0 && bg.pf_total <= 0) { bg.pf_total = ptok; bg.pf_done = ptok; }
                    if (bg.pf_ms <= 0.0) bg.pf_ms = std::chrono::duration<double, std::milli>(now - bg_t_start).count();
                    if (pf_tps > 0.0) bg_pf_tps = pf_tps;
                    if (dec_tps > 0.0) bg.tps = dec_tps;
                    bg.sec = std::chrono::duration<double>(now - bg_t_start).count();
                    best_text = bg.text;
                    total_tok = bg.tok_count;
                }

                if (verify_on && !bg.cancel_req.load()) {
                    // STEP 2: CompilerActor ground-truth compile & run
                    {
                        std::lock_guard<std::mutex> lk(bg.state_mu);
                        bg.phase = "verify";
                    }
                    std::string code_src = strip_think_block(best_text);
                    orochi::moloch::CompileReport rep = fabric.dispatch_turn(
                        orochi::moloch::ActorKind::Compiler, "verify", "pass 1",
                        [&]() { return orochi::moloch::verify_code_output(code_src, 6); });

                    std::string teacher_review;
                    if (use_student && rep.has_code && !bg.cancel_req.load()) {
                        // STEP 3: BigBrain (763B Teacher) reviews what's right & what's wrong
                        {
                            std::lock_guard<std::mutex> lk(bg.state_mu);
                            bg.phase = "review";
                        }
                        std::vector<std::pair<std::string, std::string>> tmsgs = {
                            {"system", "You are BigBrain (763B Teacher) inside MOLOCH AI-on-SoC. Give sharp, concise code reviews telling the fast Student model exactly what is right, what is wrong, and what to fix."},
                            {"user", build_teacher_review_prompt(orig_user_prompt, code_src, rep)}
                        };
                        std::string tprompt = H.format_msgs(tmsgs, false);
                        H.set_temp(0.15f);
                        double t_pf = 0, t_dec = 0; int t_gtok = 0, t_ptok = 0;
                        RepeatLoopGuard t_guard;
                        auto t_rev0 = std::chrono::steady_clock::now();
                        std::string raw_review = fabric.dispatch_turn(
                            orochi::moloch::ActorKind::BigBrain, "teacher_review", "763B critique", [&]() {
                                return H.generate_stream(tprompt, 320,
                                    [&](const std::string& p, int tc, double live_tps) -> bool {
                                        std::lock_guard<std::mutex> lk(bg.state_mu);
                                        bg.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - bg_t_start).count();
                                        bg.pf_done = tc;
                                        bg.pf_total = 320;
                                        if (live_tps > 0.0) bg.tps = live_tps;
                                        return !bg.cancel_req.load() && !t_guard.feed(p);
                                    },
                                    [&](int pfd, int pft) -> bool {
                                        std::lock_guard<std::mutex> lk(bg.state_mu);
                                        bg.pf_done = pfd;
                                        bg.pf_total = std::max(0, pft);
                                        bg.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - bg_t_start).count();
                                        double rms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_rev0).count();
                                        if (pfd > 0 && rms > 1.0) bg_pf_tps = (double)pfd / (rms / 1000.0);
                                        return !bg.cancel_req.load();
                                    },
                                    t_pf, t_dec, t_gtok, &t_ptok, nullptr);
                            });
                        teacher_review = strip_think_block(raw_review);

                        // STEP 4: TinyBrain (Student, ~100 t/s) rectifies fast if compiler failed OR Teacher requested fixes (up to 4 fast compiler passes)
                        bool need_rectify = (!rep.verified || teacher_wants_fix(teacher_review));
                        int max_passes = rep.verified ? 1 : 4;
                        std::string cur_code = code_src;
                        orochi::moloch::CompileReport cur_rep = rep;
                        for (int pass = 1; need_rectify && pass <= max_passes && !bg.cancel_req.load(); ++pass) {
                            {
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.phase = "repair";
                            }
                            std::vector<std::pair<std::string, std::string>> rmsgs = {
                                {"system", "You are TinyBrain (fast Student coder) inside MOLOCH AI-on-SoC. Fix every issue reported by CompilerActor and BigBrain Teacher cleanly. Output complete, valid, runnable files with exact markdown filename headers and zero repeated lines."},
                                {"user", build_student_rectify_prompt(orig_user_prompt, cur_code, cur_rep, teacher_review)}
                            };
                            std::string rprompt = H.student_format_msgs(rmsgs, false);
                            H.student_set_temp(std::max(0.15f, req_temp));
                            std::string rect_text;
                            bool first_r = true;
                            double r_pf = 0, r_dec = 0; int r_gtok = 0, r_ptok = 0;
                            RepeatLoopGuard r_guard;
                            int base_t = total_tok;
                            std::string pass_lbl = "student_rectify " + std::to_string(pass) + "/" + std::to_string(max_passes);
                            fabric.dispatch_turn(orochi::moloch::ActorKind::TinyBrain, "rectify", pass_lbl, [&]() {
                                H.student_generate_stream(rprompt, std::min(mt, 6144),
                                    [&](const std::string& piece, int tc, double live_tps) -> bool {
                                        bool looped = r_guard.feed(piece);
                                        rect_text += piece;
                                        std::lock_guard<std::mutex> lk(bg.state_mu);
                                        if (first_r) { bg.text.clear(); first_r = false; }
                                        bg.text += piece;
                                        bg.tok_count = base_t + tc;
                                        if (live_tps > 0.0) bg.tps = live_tps;
                                        bg.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - bg_t_start).count();
                                        return !bg.cancel_req.load() && !looped;
                                    },
                                    [&](int, int) -> bool { return !bg.cancel_req.load(); },
                                    r_pf, r_dec, r_gtok, &r_ptok, nullptr);
                            });
                            total_tok += r_gtok;
                            if (r_dec > 0.0) student_dec_tps = r_dec;
                            if (bg.cancel_req.load() || rect_text.empty()) {
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.text = best_text;
                                break;
                            }
                            {
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.phase = "verify";
                            }
                            std::string rect_src = strip_think_block(rect_text);
                            orochi::moloch::CompileReport rep2 = fabric.dispatch_turn(
                                orochi::moloch::ActorKind::Compiler, "verify", "post-rectify " + std::to_string(pass),
                                [&]() { return orochi::moloch::verify_code_output(rect_src, 6); });
                            if (rep2.verified) {
                                rep2.repaired = true;
                                rep = std::move(rep2);
                                best_text = rect_text;
                                break;
                            }
                            if (!rep.verified && rep2.has_code) {
                                cur_code = rect_src;
                                cur_rep = rep2;
                                rep = std::move(rep2);
                                best_text = rect_text;
                            } else {
                                // Never replace an already-verified Student solution with a broken refactor
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.text = best_text;
                                break;
                            }
                        }
                    } else if (!use_student && rep.has_code && !rep.verified && !bg.cancel_req.load()) {
                        {
                            std::lock_guard<std::mutex> lk(bg.state_mu);
                            bg.phase = "repair";
                        }
                        std::string repair_prompt = make_repair_prompt(orig_user_prompt, code_src, rep);
                        std::string repaired_text;
                        bool first_rep_tok = true;
                        double rep_pf_tps = 0, rep_dec_tps = 0; int rep_gtok = 0, rep_ptok = 0;
                        RepeatLoopGuard rep_guard;
                        int rep_cap = std::min(mt, 4096);
                        fabric.dispatch_turn(orochi::moloch::ActorKind::BigBrain, "repair", "pass 1/1", [&]() {
                            H.generate_stream(repair_prompt, rep_cap,
                                [&](const std::string& piece, int tc, double live_tps) -> bool {
                                    bool looped = rep_guard.feed(piece);
                                    repaired_text += piece;
                                    std::lock_guard<std::mutex> lk(bg.state_mu);
                                    if (first_rep_tok) { bg.text.clear(); first_rep_tok = false; }
                                    bg.text += piece;
                                    bg.tok_count = total_tok + tc;
                                    if (live_tps > 0.0) bg.tps = live_tps;
                                    bg.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - bg_t_start).count();
                                    return !bg.cancel_req.load() && !looped;
                                },
                                [&](int, int) -> bool { return !bg.cancel_req.load(); },
                                rep_pf_tps, rep_dec_tps, rep_gtok, &rep_ptok, nullptr);
                        });
                        if (!bg.cancel_req.load() && !repaired_text.empty()) {
                            {
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.phase = "verify";
                            }
                            std::string repaired_src = strip_think_block(repaired_text);
                            orochi::moloch::CompileReport rep2 = fabric.dispatch_turn(
                                orochi::moloch::ActorKind::Compiler, "verify", "post-repair",
                                [&]() { return orochi::moloch::verify_code_output(repaired_src, 6); });
                            if (rep2.verified) rep2.repaired = true;
                            if (rep2.has_code) {
                                rep = std::move(rep2);
                            } else {
                                std::lock_guard<std::mutex> lk(bg.state_mu);
                                bg.text = best_text;
                            }
                        } else if (repaired_text.empty()) {
                            std::lock_guard<std::mutex> lk(bg.state_mu);
                            bg.text = best_text;
                        }
                    }

                    std::string mj = build_moloch_json(rep, fabric, teacher_review, student_dec_tps);
                    std::lock_guard<std::mutex> lk(bg.state_mu);
                    bg.moloch_json = std::move(mj);
                }

                std::lock_guard<std::mutex> lk(bg.state_mu);
                bg.sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - bg_t_start).count();
                bg.phase = bg.cancel_req.load() ? "stopped" : "done";
            });
            send_json(cfd, "{\"job_id\":" + std::to_string(jid) + "}");
        } else if (req.rfind("POST /v1/chat/completions", 0) == 0) {
            bg.cancel_req.store(true);
            if (worker.joinable()) worker.join();
            auto msgs = parse_messages(body);
            std::string orig_user_prompt = extract_last_user_prompt(msgs);
            std::string fprompt = H.format_msgs(msgs, parse_req_think(body));
            bool verify_on = parse_req_bool(body, "\"verify\"", false);
            H.set_temp(parse_req_temp(body, 0.2f));
            int mt = parse_max_tokens(body);
            bool stream = ModelConfig::get_bool(body, "stream", false);
            double pf_tps = 0, dec_tps = 0; int gtok = 0, ptok = 0; bool hit_eos = false;
            if (stream) {
                std::string hdr = "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n";
                send_all(cfd, hdr.data(), hdr.size());
                std::string full_text;
                if (verify_on) {
                    fabric.clear_trace();
                    record_memory_turn();
                    if (H.dspark_active) fabric.activate(orochi::moloch::ActorKind::TinyBrain);
                }
                auto run_sse = [&]() {
                    H.generate_stream(fprompt, mt,
                        [&](const std::string& piece, int, double) -> bool {
                            if (verify_on) full_text += piece;
                            std::string ev = "data: {\"id\":\"" + H.chat_id + "\",\"object\":\"chat.completion.chunk\",\"model\":\"" + H.mlabel +
                                "\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"" + json_escape(piece) + "\"},\"finish_reason\":null}]}\n\n";
                            return send_all(cfd, ev.data(), ev.size());
                        },
                        [&](int, int) -> bool { return !oro_client_disconnected(cfd); },
                        pf_tps, dec_tps, gtok, &ptok, &hit_eos);
                };
                if (verify_on) {
                    fabric.dispatch_turn(orochi::moloch::ActorKind::BigBrain, "prefill+decode", H.mlabel, run_sse);
                    if (H.dspark_active) {
                        fabric.record_trace(orochi::moloch::actor_kind_name(orochi::moloch::ActorKind::TinyBrain),
                                            "speculate", "DSpark active", 0.0, true);
                    }
                } else {
                    run_sse();
                }
                std::string fr = hit_eos ? "stop" : "length";
                std::string moloch_suffix;
                if (verify_on && !oro_client_disconnected(cfd)) {
                    std::string code_src = strip_think_block(full_text);
                    auto rep = fabric.dispatch_turn(orochi::moloch::ActorKind::Compiler, "verify", "stream", [&]() {
                        return orochi::moloch::verify_code_output(code_src, 6);
                    });
                    moloch_suffix = ",\"moloch\":" + build_moloch_json(rep, fabric);
                }
                std::string tail = "data: {\"id\":\"" + H.chat_id + "\",\"object\":\"chat.completion.chunk\",\"model\":\"" + H.mlabel +
                    "\",\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"" + fr + "\"}]" + moloch_suffix + "}\n\ndata: [DONE]\n\n";
                send_all(cfd, tail.data(), tail.size());
            } else {
                std::string text;
                std::string moloch_suffix;
                if (verify_on) {
                    fabric.clear_trace();
                    record_memory_turn();
                    if (H.dspark_active) fabric.activate(orochi::moloch::ActorKind::TinyBrain);
                    text = fabric.dispatch_turn(orochi::moloch::ActorKind::BigBrain, "prefill+decode", H.mlabel, [&]() {
                        return H.generate_stream(fprompt, mt,
                            [&](const std::string&, int, double) -> bool { return !oro_client_disconnected(cfd); },
                            [&](int, int) -> bool { return !oro_client_disconnected(cfd); },
                            pf_tps, dec_tps, gtok, &ptok, &hit_eos);
                    });
                    if (H.dspark_active) {
                        fabric.record_trace(orochi::moloch::actor_kind_name(orochi::moloch::ActorKind::TinyBrain),
                                            "speculate", "DSpark active", 0.0, true);
                    }
                    if (!oro_client_disconnected(cfd)) {
                        std::string code_src = strip_think_block(text);
                        auto rep = fabric.dispatch_turn(orochi::moloch::ActorKind::Compiler, "verify", "pass 1", [&]() {
                            return orochi::moloch::verify_code_output(code_src, 6);
                        });
                        if (rep.has_code && !rep.verified && !oro_client_disconnected(cfd)) {
                            std::string repair_prompt = make_repair_prompt(orig_user_prompt, code_src, rep);
                            double rep_pf_tps = 0, rep_dec_tps = 0; int rep_gtok = 0, rep_ptok = 0; bool rep_eos = false;
                            std::string repaired_text = fabric.dispatch_turn(orochi::moloch::ActorKind::BigBrain, "repair", "pass 1/1", [&]() {
                                return H.generate_stream(repair_prompt, mt,
                                    [&](const std::string&, int, double) -> bool { return !oro_client_disconnected(cfd); },
                                    [&](int, int) -> bool { return !oro_client_disconnected(cfd); },
                                    rep_pf_tps, rep_dec_tps, rep_gtok, &rep_ptok, &rep_eos);
                            });
                            if (!repaired_text.empty() && !oro_client_disconnected(cfd)) {
                                auto rep2 = fabric.dispatch_turn(orochi::moloch::ActorKind::Compiler, "verify", "post-repair", [&]() {
                                    return orochi::moloch::verify_code_output(strip_think_block(repaired_text), 6);
                                });
                                if (rep2.verified) rep2.repaired = true;
                                if (rep2.has_code) {
                                    text = std::move(repaired_text);
                                    gtok += rep_gtok;
                                    hit_eos = rep_eos;
                                    rep = std::move(rep2);
                                }
                            }
                        }
                        moloch_suffix = ",\"moloch\":" + build_moloch_json(rep, fabric);
                    }
                } else {
                    text = H.generate_stream(fprompt, mt,
                        [&](const std::string&, int, double) -> bool { return !oro_client_disconnected(cfd); },
                        [&](int, int) -> bool { return !oro_client_disconnected(cfd); },
                        pf_tps, dec_tps, gtok, &ptok, &hit_eos);
                }
                std::string fr = hit_eos ? "stop" : "length";
                char tb[256];
                std::snprintf(tb, sizeof(tb),
                    "\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d},\"timings\":{\"prompt_per_second\":%.2f,\"predicted_per_second\":%.2f}",
                    ptok, gtok, ptok + gtok, pf_tps, dec_tps);
                std::string resp = "{\"id\":\"" + H.chat_id + "\",\"object\":\"chat.completion\",\"model\":\"" + H.mlabel +
                    "\",\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"" + json_escape(text) +
                    "\"},\"finish_reason\":\"" + fr + "\"}]," + std::string(tb) + moloch_suffix + "}";
                send_json(cfd, resp);
            }
        } else {
            send_json(cfd, "{\"error\":\"not found\"}", "404 Not Found");
        }
        oro_close_sock(cfd);
    }
    return 0;
}

} // namespace orochi
