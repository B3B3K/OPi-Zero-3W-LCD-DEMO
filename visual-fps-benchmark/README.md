# Orange Pi Zero 3W — Visual FPS Benchmark (`opi-fps-bench`)

Native C11 / OpenMP / PowerVR OpenCL 3.0 / VeriSilicon VIPLite NPU (`libawnn.so`) real-time X11 (`XShm` zero-copy) visual FPS benchmark for the **Orange Pi Zero 3W (Allwinner A733)** and 240×240 / 480×480 ST7789 IPS LCD HAT.

## Benchmarked Hardware Engines
1. **GPU (`PowerVR B-Series BXM-4-64`)** — OpenCL 3.0 GPU 3D Whitted Raytracer (`2×2` supersampled anti-aliasing, 3-bounce reflections & ray-traced shadows, ~2.2M rays/frame).
2. **CPU Single-Core (`1 Thread`)** — Exact same 4× SSAA 3D Whitted Raytracer pinned to 1 ARMv9 thread for 1:1 visual comparison.
3. **CPU Multi-Core (`8 Threads`)** — Exact same 4× SSAA 3D Whitted Raytracer parallelized across all 8 ARMv9 cores (`2× Cortex-A76 + 6× Cortex-A55`) via OpenMP.
4. **NPU (`VeriSilicon VIPLite /dev/vipcore`)** — Live animated pan/zoom `640×640` YOLOv5 hardware inference with C feature-pyramid decoding, NMS, and real-time neon bounding boxes.
5. **`[RUN ALL]` Automated Suite** — Runs a timed 3.5s visual pass on each engine and renders a side-by-side FPS comparison scoreboard + live 120-frame sparkline.

## Measured Reference Scores (`DISPLAY=:0`, 480×480 LCD Desktop)
| Engine | Workload | Avg FPS | Frame Time / Notes |
| :--- | :--- | :---: | :--- |
| **GPU (PowerVR BXM-4-64)** | OpenCL 3.0 3D Raytracer (4× SSAA) | **90.3 FPS** | `11.07 ms` (**4.8×** vs 1-Core CPU) |
| **CPU Single-Core (1T)** | ARMv9 3D Raytracer (4× SSAA) | **18.8 FPS** | `53.07 ms` |
| **CPU Multi-Core (8T)** | OpenMP 8-Thread Raytracer (4× SSAA) | **59.4 FPS** | `16.85 ms` (**3.15×** multi-core scaling) |
| **NPU (VIPLite `/dev/vipcore`)** | Animated `640×640` YOLOv5 + Boxes | **28.6 FPS** | **29.9 FPS** pure NPU hardware |

## Build & Run
```bash
sudo apt install -y build-essential libx11-dev libxext-dev libjpeg-dev
sudo ./install.sh

# Interactive mode (click tabs [1:GPU] [2:1-CORE] [3:8-CORE] [4:NPU] [RUN ALL] or press 1..5 / F / Q)
DISPLAY=:0 opi-fps-bench

# Auto-run all 4 engines and display the comparison scoreboard
DISPLAY=:0 opi-fps-bench --bench-all
```
