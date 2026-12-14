<div align="center">
  <img src="docs/branding/banner.svg" alt="OPTICKS — From Physics to Pixels" width="840" />

  **Advanced Real-Time Rendering Research Framework**

  GPU-Driven Rendering · Hybrid Ray Tracing · Neural Graphics

  ![Status](https://img.shields.io/badge/status-in%20development-697789?style=flat-square)
  ![C++](https://img.shields.io/badge/C%2B%2B-native-697789?style=flat-square)
</div>

## Overview

Opticks is a rendering research project exploring modern GPU architectures, real-time light transport, and platform-specific rendering strategies. Its name pays tribute to Isaac Newton's *Opticks* (1704), and its visual identity reflects the transition from continuous physics to discrete, colored sampling.

## Renderer architecture

The following describes the intended architecture, not a claim of implemented features.

| Renderer | Graphics API | Research direction |
| --- | --- | --- |
| FrontierRenderer | DirectX 12 | GPU-driven rendering and advanced real-time graphics |
| MobileRenderer | Vulkan | Efficient mobile rendering and tile-aware optimization |
| HMobileRenderer | Metal 4 | Hybrid ray tracing and neural rendering |

The three renderers retain independent rendering strategies. Shared infrastructure should be introduced where it provides measurable value without obscuring platform-specific capabilities.

## Research areas

- GPU-driven visibility, meshlets, indirect execution, and resource management.
- Real-time light transport, hybrid ray tracing, and temporal reconstruction.
- Mobile GPU architecture, bandwidth, frame latency, and energy efficiency.
- Neural graphics and AI-assisted rendering engineering.
- Cross-platform graphics infrastructure and automated validation.

## Project status

This repository is initialized as a research project. Renderer source code has not yet been migrated. Implementation status, build instructions, and feature support will be documented as the codebase evolves.

## Naming and identity

See [Brand identity](docs/branding/README.md). Opticks is inspired by Newton's historical work and is not affiliated with NVIDIA OptiX or other projects named Opticks.

