# Additions

Tracking for changes and additions to the code that are not yet part of a
milestone: new features, build tooling, experiments, and alternate
implementations (for example custom renderers or viewport backends).

This is a *tracker*, not a design spec. Keep entries short. For behavior,
follow the project's spec process; for long decisions use
`SPECIFICATION_QUESTIONS.md`, and for build status use `PROGRESS.md` /
`STATUS.md`.

## Contents

- [TRACKER.md](TRACKER.md) — the running list of additions and their status.

## What belongs here

- A new tool, renderer, viewport, or subsystem being explored or built.
- Build/QA tooling added around the project.
- An experiment whose outcome should be remembered.

## How to add an entry

1. Add one row to the table in `TRACKER.md` (newest at the bottom).
2. Status: `Exploring`, `Provisional`, `In progress`, `Done`, or `Parked`.
3. Link to any spec, GUI QA note, or relevant code path.
4. When an addition lands in a milestone, move the detail to `PROGRESS.md`
   and mark the tracker row `Done`.
