# MOLOCH — Going Micro on AI

> **Monoliths became Microservices. Giant LLMs sparked SLMs. Now AI runtimes go Micro.**
>
> **MOLOCH** is an **AI-on-SoC** built on a native C++17 **Virtual Actor Fabric** and **OROCHI Pure Vulkan 1.2** — packing a **`~100 tok/s` Student Actor**, a **`763B` Teacher Actor**, a real **`CompilerActor`**, and a **`256K` 4-Tier Memory Actor** into **one `2.95 MiB` binary** (`0% CUDA`, `0% Python`) on a single **`16 GB` consumer GPU**.

---

## Why Go Micro on AI?

Every era of systems engineering breaks down the monolith once it hits its ceiling:

- **Backend software** moved from **Monoliths -> Microservices** for isolation, speed, and fault tolerance.
- **Model weights** moved from **Giant LLMs -> Small Language Models (SLMs)** for fast, focused execution.
- **Local AI runtimes are still stuck in the monolith era** — one giant stateless inference loop wrapped in gigabytes of Python/CUDA glue, streaming 7,000 tokens of unverified code and hoping it compiles.

**MOLOCH breaks the AI monolith into isolated, stateful Virtual Actors** — all communicating over deterministic, traced turns inside a single **`2.95 MiB`** native binary.

Instead of asking one slow giant model to grind out everything blindly, MOLOCH composes specialized **Micro-Actors** on one piece of silicon:

```mermaid
flowchart LR
    User["Developer / IDE / API"] --> Fabric["MOLOCH Virtual Actor Fabric (orochi::moloch::ActorFabric)"]
    Fabric --> Tiny["TinyBrain Actor (Student SLM · ~100 t/s · 2.58 GiB VRAM)"]
    Tiny -->|"1. Codes First"| Comp["Compiler Actor (g++ / python3 / gcc / rustc / go / node Sandbox)"]
    Comp -->|"2. Real Build & Test Diagnostics"| Big["BigBrain Actor (763B Teacher + 196B Engram · 12.34 GiB VRAM)"]
    Big -->|"3. Surgical Critique (Right / Wrong / Fix)"| Tiny
    Fabric <--> Mem["MemoryFabric Actor (16 GB VRAM · HostGPU · DDR5 · O_DIRECT NVMe · 256K KV)"]
```

---

## The 4 Virtual Actors Inside MOLOCH v0.1

Every actor lives inside `src/moloch/actor_fabric.hpp` (`orochi::moloch::ActorFabric`) with its own isolated turn lock (`turn_mu`), lazy activation lifecycle, and live latency/status telemetry (`ActorTrace` JSON):

1. **`TinyBrain` Actor (Fast Student SLM — Codes First):** Co-resident `Qwen3-4B-Instruct-2507` (`2.58 GiB` VRAM, 36/36 GPU layers, Pure Vulkan 1.2 DP4A). Writes full multi-file code immediately at **`~100 tok/s`** and rectifies errors cleanly in seconds.
2. **`Compiler` Actor (Deterministic Ground-Truth Verifier):** Real native sandbox (`src/moloch/compiler_actor.hpp`) with generic multi-file extraction (zero static file-extension whitelists), ephemeral RAII `/tmp` cleanup, and real compilation + execution (`g++`, `python3`, `gcc`, `rustc`, `go`, `node`).
3. **`BigBrain` Actor (763B Frontier Teacher — Reviews & Guides):** Co-resident `DeepSeek-V4.1-Flash-1214` (`763B IQ1_S`) + `196B Engram` + lossless `DSpark` + `256K KV Vault` (`12.34 GiB` VRAM). Reads the Student's code alongside real compiler output, tells the Student exactly what's right and what's wrong, and directs surgical fixes.
4. **`MemoryFabric` Actor (4-Tier Heterogeneous Silicon Substrate):** Deterministically budgets VRAM (`15.04 GiB` total co-resident inside `16 GB`), zero-copy HostGPU RAM, DDR5 (`<= 52 GiB` VmRSS), and 8-thread `O_DIRECT` NVMe (`256K` KV working set in `136 MiB` VRAM).

---

## Day-to-Day Developer Workflow & Benefits

- **Catch Errors Early, Inside the Runtime:** Syntax bugs, missing headers, type mismatches, and failing assertions are caught by `CompilerActor` and fixed *during* generation — before code ever hits your editor.
- **SLM Speed + Frontier Judgment:** You get `~100 tok/s` fast coding from the Student Actor backed by `763B` architectural review from the Teacher Actor on one `16 GB` GPU (`RTX 5060 Ti`).
- **Zero Blind Trust (Live Badges & Actor Traces):** Watch every actor turn live (`STREAM` -> `VERIFY` -> `TEACHER REVIEW` -> `STUDENT RECTIFY`) and inspect the final badge (**`MOLOCH VERIFIED · PASS`** or **`COMPILE FAILED`** with collapsible compiler diagnostics, Teacher critique, and per-actor latency).
- **Drop-In IDE & Automation Ecosystem:** Point Cursor, Cline, Continue, Zed, or any OpenAI-compatible CLI at `http://localhost:8080/v1`, or call `POST /api/verify` and `GET /api/moloch` from scripts and git hooks.
- **100% Offline, Private & Portable:** Single **`2.95 MiB`** stripped Pure Vulkan 1.2 binary on Linux or Windows — **`0% CUDA`**, **`0% Python`**, zero cloud bills, zero data leaving your machine.

---

## Quick Start

### 1. Build (Linux, Pure Vulkan 1.2)
Requires `g++` (C++17), `glslangValidator`, and `libvulkan-dev` (`0% CUDA`, `0% Python`):

```bash
make -j$(nproc)
ls -lh build/moloch
```

### 2. Run Co-Resident AI-on-SoC (Student + 763B Teacher + Compiler)

```bash
OROCHI_RAM_CAP_MB=49152 ./build/moloch run /path/to/deepseek41 \
  --student /path/to/Qwen3-4B-Instruct-2507-Q4_K_M.gguf \
  --student-ctx 16384 \
  --max-ctx 262144 \
  --port 8080 --host 0.0.0.0
```

Open `http://localhost:8080` in your browser or point any OpenAI-compatible IDE plugin at `http://localhost:8080/v1`.

### 3. Runtime Endpoints
- `GET /` — Built-in MOLOCH AI-on-SoC Web UI (`Verify: ON/OFF`, live actor phase HUD, verification badges)
- `GET /health` — Live co-resident VRAM, Student/Teacher status, `256K` KV, `0% CUDA`
- `GET /api/moloch` — Live `ActorFabric` cell states & turn trace JSON
- `POST /api/verify` — Standalone `CompilerActor` compile & run verification endpoint
- `POST /v1/chat/completions` — OpenAI-compatible API (pass `"verify": true` to enable `CompilerActor`)

---

## Verified v0.1 Reference Numbers (`RTX 5060 Ti 16 GB` · Pure Vulkan 1.2)

- **Binary Size:** `2.95 MiB` (`3,091,184 B` stripped), `0` compiler warnings, `0% CUDA`, `0% Python`
- **Co-Resident VRAM (`nvidia-smi`):** `15.04 GiB / 15.93 GiB` (`TinyBrain 4B`: `2.58 GiB` + `BigBrain 763B + 196B Engram + 256K KV`: `12.34 GiB`)
- **Host RAM:** `46.62 GiB` VmRSS (`47.94 GiB` peak `<= 52 GiB`)
- **Student Actor Speed (`TinyBrain`):** `~100 tok/s` (`94–131 tok/s` measured, `0.3–0.6s` prefill)
- **Context Window:** `262,144` (`256K` KV Vault in `136.0 MiB` VRAM)

---

## Architecture Deep Dive

See [docs/MOLOCH_AI_ON_SOC.md](docs/MOLOCH_AI_ON_SOC.md) for the full **AI-on-SoC** technical specification, sequence diagrams, and memory-fabric design.

---

## Future Roadmap — Toward a Complete Local AI Ecosystem

MOLOCH v0.1 proves the core **Micro-Actor AI-on-SoC** architecture inside a single `<= 3 MiB` Pure Vulkan binary. Next releases expand MOLOCH into a full persistent local AI ecosystem:

- **Built-In Long-Term Memory (`MemoryActor`):** Native persistent episodic & project memory embedded directly inside the SoC — remembering codebase conventions, past compiler fixes, architectural decisions, and preferences across sessions completely offline.
- **Beyond Coding — Multi-Domain Specialist Actors:** Dynamic, on-demand micro-actors for research, DevOps/infrastructure, data analysis, security auditing, documentation, and verification running over the same virtual actor fabric.
- **Surgical Diff Patching & Full Project Test Suites:** Workspace-aware incremental builds, line-level diff repairs, and full test-runner integration (`ctest`, `pytest`, `cargo test`, `npm test`).
- **OS-Level Zero-Trust Sandboxing:** Hardened Linux namespace / `seccomp` / `rlimit` isolation inside `CompilerActor` for safely executing untrusted generated code and toolchains.
- **Instant Project Checkpoints (`.orokv` Snapshots):** Persisting `256K` KV Vault state and hot expert working sets to NVMe for sub-second warm switching between repositories and tasks.
- **Multi-Node Consumer GPU Fabric:** Linking multiple everyday 8–16 GB desktops or laptops over LAN into a unified actor fabric while keeping the zero-dependency Pure Vulkan 1.2 footprint.

---

## License

Apache License 2.0 — see [LICENSE](LICENSE).
