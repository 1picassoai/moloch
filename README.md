# MOLOCH — AI-on-SoC

> **Powered by OROCHI Pure Vulkan 1.2** · Single **`2.95 MiB`** stripped C++17 binary · **`0% CUDA`** · **`0% Python`** · Co-Resident **`~100 tok/s` Student** + **`763B` Teacher** + **Real `CompilerActor`** on a single **`16 GB`** Consumer GPU

MOLOCH reframes local AI from a monolithic text generator into a self-contained **AI-on-SoC (System-on-Chip)**.

Instead of streaming unverified code from a cloud API or gigabytes of Python/CUDA glue, MOLOCH runs a **4-Cell Virtual Actor Fabric** inside one portable native binary:

1. **`TinyBrain` (Fast Student Coder)** — Co-resident `Qwen3-4B-Instruct-2507` (`2.58 GiB` VRAM, Pure Vulkan 1.2 DP4A) **codes first at `~100 tok/s`**.
2. **`CompilerActor` (Ground-Truth Verifier)** — Generic multi-file extraction (zero static extension whitelists), ephemeral RAII sandboxes, and real local compilation + execution (`g++`, `python3`, `gcc`, `rustc`, `go`, `node`).
3. **`BigBrain` (763B Frontier Teacher)** — Co-resident `DeepSeek-V4.1-Flash-1214` (`763B IQ1_S`) + `196B Engram` + lossless `DSpark` + `256K KV Vault` (`12.34 GiB` VRAM) reviews the Student's code and compiler diagnostics, telling the Student exactly what is right, what is wrong, and what to fix.
4. **`MemoryFabricActor` (4-Tier Heterogeneous Memory)** — Enforces strict consumer hardware bounds across `16 GB` VRAM (`15.04 GiB` co-resident), zero-copy HostGPU RAM, DDR5 (`<= 52 GiB` VmRSS), and 8-thread `O_DIRECT` NVMe.

---

## Core Features & Developer Benefits

- **Catch Errors Early, Inside the Runtime:** Compiler errors, missing headers, type mismatches, and failing assertions are caught by `CompilerActor` and rectified by `TinyBrain` + `BigBrain` *before* you paste code into your editor.
- **Student Speed + Frontier Review:** `~100 tok/s` fast multi-file drafting paired with `763B` architectural review — both co-resident on one `16 GB` GPU (`RTX 5060 Ti`).
- **Honest Verification Badges & Live Telemetry:** Built-in mobile-clean Web UI (`Verify: ON/OFF` toggle, live `VERIFY` / `TEACHER REVIEW` / `STUDENT RECTIFY` phases, green `MOLOCH VERIFIED` or red `COMPILE FAILED` badges with collapsible compiler diagnostics, Teacher critique, and per-actor latency traces).
- **Drop-In IDE & Automation APIs:** Point Cursor, Cline, Continue, Zed, or any OpenAI-compatible CLI at `http://localhost:8080/v1`, or call `POST /api/verify` and `GET /api/moloch` directly from scripts and git hooks.
- **100% Offline, Private & Zero-Dependency:** Single **`2.95 MiB`** stripped Pure Vulkan 1.2 binary on Linux or Windows (`0% CUDA`, `0% Python`, `0` Docker containers).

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

### 3. Endpoints
- `GET /` — Built-in MOLOCH AI-on-SoC Web UI (`Verify: ON/OFF`, live phase HUD, badges)
- `GET /health` — Live co-resident VRAM, Student/Teacher status, `256K` KV, `0% CUDA`
- `GET /api/moloch` — Live `ActorFabric` cell states & turn trace JSON
- `POST /api/verify` — Standalone `CompilerActor` compile & run verification endpoint
- `POST /v1/chat/completions` — OpenAI-compatible API (pass `"verify": true` to enable `CompilerActor`)

---

## Verified v0.1 Reference Numbers (`RTX 5060 Ti 16 GB` · Pure Vulkan 1.2)

- **Binary Size:** `2.95 MiB` (`3,091,184 B` stripped), `0` compiler warnings, `0% CUDA`, `0% Python`
- **Co-Resident VRAM (`nvidia-smi`):** `15.04 GiB / 15.93 GiB` (`TinyBrain 4B`: `2.58 GiB` + `BigBrain 763B + 196B Engram + 256K KV`: `12.34 GiB`)
- **Host RAM:** `46.62 GiB` VmRSS (`47.94 GiB` peak `<= 52 GiB`)
- **Student Speed (`TinyBrain`):** `~100 tok/s` (`94–131 tok/s` measured, `0.3–0.6s` prefill)
- **Context Window:** `262,144` (`256K` KV Vault in `136.0 MiB` VRAM)

---

## Architecture Deep Dive

See [docs/MOLOCH_AI_ON_SOC.md](docs/MOLOCH_AI_ON_SOC.md) for the full **AI-on-SoC** technical specification, Mermaid actor-fabric & 4-tier memory diagrams, and v0.1 technical details.

---

## Future Roadmap — Toward a Complete Local AI Ecosystem

MOLOCH v0.1 establishes the core **AI-on-SoC** foundation (Student + Teacher + Compiler + 4-Tier Memory Fabric in one `<= 3 MiB` Pure Vulkan binary). Next releases expand MOLOCH into a self-contained, persistent local AI ecosystem:

- **Built-In Long-Term Memory (`MemoryActor`):** Native persistent episodic & project memory embedded directly inside the SoC — remembering your codebase conventions, past compiler fixes, architectural decisions, and preferences across sessions completely offline.
- **Beyond Coding — Multi-Domain Specialist Actors:** Dynamic, on-demand specialist actors for research, DevOps/infrastructure, data analysis, security auditing, documentation, and verification running over the same virtual actor fabric.
- **Surgical Diff Patching & Full Project Test Suites:** Moving from file-level sandbox checks to workspace-aware incremental builds, line-level diff repairs, and full test-runner integration (`ctest`, `pytest`, `cargo test`, `npm test`).
- **OS-Level Zero-Trust Sandboxing:** Hardened Linux namespace / `seccomp` / `rlimit` isolation inside `CompilerActor` for safely executing untrusted generated code and toolchains.
- **Instant Project Checkpoints (`.orokv` Snapshots):** Persisting `256K` KV Vault state and hot expert working sets to NVMe for sub-second warm switching between repositories and tasks.
- **Multi-Node Consumer GPU Fabric:** Linking multiple everyday 8–16 GB desktops or laptops over LAN into a unified actor fabric while keeping the zero-dependency Pure Vulkan 1.2 footprint.

---

## License

Apache License 2.0 — see [LICENSE](LICENSE).
