---
title: Threads and frame timing
section: Reverse engineering
order: 3
description: Reverse-engineering records for Forza Horizon 2 (TU2) simulation stepping, GPU ring-room and job-queue waits, and frame pacing.
---

# Threads and frame timing

Reverse-engineering records for *Forza Horizon 2* (Xbox 360, TU2 `0.0.2.12`) simulation stepping, GPU synchronization waits, and frame pacing. Every record below is rendered directly from [`docs/findings/threads.toml`](https://github.com/arcanite24/lavender-shift/blob/main/docs/findings/threads.toml).

## Simulation

{{findings:threads/Simulation}}

## GPU waits

{{findings:threads/GPU waits}}

## Pacing

{{findings:threads/Pacing}}
