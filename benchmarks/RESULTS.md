# Ass Reproducible Browser & Agent Benchmark Results

- **Measured at:** 2026-12-08T06:26:11.829939+00:00
- **Machine:** Apple M4 Pro · 12 cores · 24 GB RAM · macOS 27.2.1 (26B131)
- **Repo Commit:** `74e0dfd`
- **Isolation:** Local `127.0.0.1` suites, isolated temp profiles, `proc_pid_rusage(RUSAGE_INFO_V4)` physical footprint. Absent browsers are reported transparently as `not_installed` (zero mocking).

## Cross-Browser Comparison

| Browser | Cold Launch | Warm Launch | Speedometer 3.1 | JetStream 2.2 | 1-Tab RAM | 25-Tab RAM | 30s Idle Wakeups | Bundle | Idle Network |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Ass** | 297.76 ms | 294.88 ms | 57.7 | 593.16 | 158.37 MB | 626.12 MB | 2.33/s | 353.1 MB | 0/0 |
| **Google Chrome** | 334.32 ms | 310.64 ms | 57.5 | 591.08 | 255.09 MB | 836.79 MB | 12.69/s | 1500.3 MB | 9/17 |
| **Safari** | — | — | 54.2 | 602.22 | — | — | — | OS-bundled | — |
| **Brave Browser** | 344.15 ms | 364.94 ms | 53.0 | 588.91 | 167.9 MB | 857.54 MB | 4.2/s | 613.2 MB | 3/14 |
| **Arc** | — | — | — | — | — | — | — | 891.0 MB | 6/9 |
| **Dia** | — | — | 54.7 | 596.65 | 370.26 MB | 1193.02 MB | 96.85/s | 1323.5 MB | 9/16 |
| **Firefox** | 760.03 ms | 774.82 ms | 44.4 | 369.94 | 623.36 MB | 893.92 MB | 11.52/s | 527.9 MB | 8/58 |
| **Zen Browser** | 1104.89 ms | 1129.22 ms | 44.5 | 374.93 | 690.5 MB | 977.84 MB | 7.39/s | 598.1 MB | 10/63 |

### Measurement Notes

- **Safari:** `safaridriver` launches WebKit XPC processes under `launchd` outside the driver PID tree, and `/Applications/Safari.app` is a macOS Cryptex symlink (`OS-bundled`), so PID-tree RAM/wakeups and standalone bundle size are omitted (`—`).
- **Arc:** Refuses headless CDP connections on this build; bundle size and idle proxy network traffic are still measured.
- **Idle Wakeups:** Table reports `ri_interrupt_wkups/s` across each browser's full PID tree for strict parity; Ass `ri_pkg_idle_wkups` is `0.2/s` at `0.24%` avg CPU.

### Skipped / Not Installed Browsers

- **Orion** (`orion`): `not_installed` (/Applications/Orion.app)
- **Vivaldi** (`vivaldi`): `not_installed` (/Applications/Vivaldi.app)
- **Microsoft Edge** (`edge`): `not_installed` (/Applications/Microsoft Edge.app)
- **Opera** (`opera`): `not_installed` (/Applications/Opera.app)
- **Ardia** (`ardia`): `not_installed` (/Applications/Ardia.app)
- **Helium** (`helium`): `not_installed` (/Applications/Helium.app)
- **Cra** (`cra`): `not_installed` (/Applications/Cra.app)
- **Crest** (`crest`): `not_installed` (/Applications/Crest.app)
- **BrowserOS** (`browseros`): `not_installed` (/Applications/BrowserOS.app)

## Ass Agent Benchmark (`scripts/bench-agent.py`)

| Mode | Cold Socket Ready | SPA Task | Tree RSS | `-i` Snapshot Tokens | `--diff` Tokens | Hidden Prompt Injection Blocked |
| --- | ---: | ---: | ---: | ---: | ---: | :---: |
| `headless` | 4785.2 ms | 109.4 ms | 471.6 MB | 440 | 25 | YES |
| `headless_fast` | 2333.7 ms | 101.3 ms | 471.2 MB | 440 | 25 | YES |
