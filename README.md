# RISC‑V Out‑of‑Order (OoO) Simulator — Tomasulo‑style Scheduling

A cycle‑accurate (step-by-step) **RISC‑V integer** out‑of‑order execution simulator written in **C++**, built to make Tomasulo’s algorithm feel concrete: you can watch instructions move through **dispatch → issue → execute → retire**, while seeing **RAT mappings, physical register readiness, a free list, and the ROB** update every cycle.

This repository contains the **command‑line** simulator (it prints a full “live state” trace each cycle).

## Table of contents

- [What you get](#what-you-get)
- [Quick start](#quick-start)
- [Assembly input format (`program.asm`)](#assembly-input-format-programasm)
- [Example programs](#example-programs)
- [Tomasulo’s algorithm (the idea)](#tomasulos-algorithm-the-idea)
- [How this simulator implements Tomasulo‑style execution](#how-this-simulator-implements-tomasulo-style-execution)
- [What the output shows](#what-the-output-shows)
- [How to read the trace](#how-to-read-the-trace)
- [Notes / limitations (by design)](#notes--limitations-by-design)
- [Why Tomasulo matters (quick intuition)](#why-tomasulo-matters-quick-intuition)

---

## What you get

- **Register renaming** with a **Register Alias Table (RAT)** and a **64‑entry physical register file**
- A **free‑list** allocator for physical registers (p32…p63)
- **Reorder Buffer (ROB)** for **in‑order architectural commit**
- **Out‑of‑order issue** (ready instructions can bypass older stalled ones)
- **Simple memory model** (`map<int,int>`) + a conservative **load/store ordering rule**
- **Cycle trace + final stats**: cycles, IPC, operand stalls, memory‑order stalls, OoO issue count

---

## Quick start

### Run the already-built binary
If `m.exe` is present in the folder:

```bash
./m.exe
```

### Build from source
Using MinGW g++:

```bash
g++ -std=c++17 -O2 -o m.exe main.cpp
```

Then run:

```bash
./m.exe
```

Input program is read from `program.asm` in the same directory.

---

## Assembly input format (`program.asm`)

Supported instructions (RISC‑V‑like syntax):

| Instruction | Format | Latency |
|---|---|---:|
| ADD / SUB | `add rd, rs1, rs2` | 1 |
| MUL | `mul rd, rs1, rs2` | 3 |
| ADDI | `addi rd, rs1, imm` | 1 |
| LW | `lw rd, imm(rs1)` | 2 |
| SW | `sw rs2, imm(rs1)` | 2 |

Parsing notes:

- Comments start with `#` and are ignored.
- Commas and parentheses are optional in practice (the parser normalizes `, ( )` into spaces).
- Registers are `x0`…`x31`.

---

## Example programs

### 1) Simple OoO-friendly arithmetic

```asm
addi x1, x0, 10
addi x2, x0, 20
addi x3, x0, 3

mul  x4, x1, x2      # x4 = 10 * 20 = 200
add  x5, x4, x3      # x5 = 200 + 3 = 203
add  x6, x2, x1      # independent once x1/x2 are ready
add  x7, x3, x1
```

### 2) Load-after-store ordering + RAW hazards (from the report)

This program is useful for seeing the simulator’s **memory-order stall** rule (loads wait for older stores to retire) plus normal RAW dependence stalls:

```asm
addi x1, x0, 100    # base address
addi x2, x0, 25
sw   x2, 0(x1)      # mem[100] = 25
lw   x3, 0(x1)      # will wait until the older store retires
addi x4, x3, 5      # RAW on x3
mul  x5, x4, x2     # 3-cycle multiply shows long-latency OoO behavior
```

---

## Tomasulo’s algorithm (the idea)

Tomasulo’s algorithm is a classic way to achieve **dynamic scheduling** (out‑of‑order execution) while preserving **in‑order architectural results**.

At a high level, it solves three core problems:

1. **Register hazards (RAW/WAR/WAW)**
   - Fix: **register renaming** so independent writers don’t fight over the same architectural name.
2. **Keeping functional units busy**
   - Fix: **issue ready work** even if older instructions are stalled.
3. **Precise state** (the program must *appear* to run in order)
   - Fix: commit results in order (often via a **ROB**).

Traditional Tomasulo structures you’ll see in textbooks:

- **Reservation Stations (RS):** hold instructions waiting for operands.
- **Tags:** identify “who will produce this operand.”
- **CDB (Common Data Bus):** broadcasts results so waiting instructions become ready.
- (Modern variants) **ROB:** ensures precise exceptions + in‑order retirement.

---

## How this simulator implements Tomasulo‑style execution

This code is “Tomasulo‑style” (dynamic scheduling + renaming + commit), implemented with a small set of queues and tables.

### Key structures (mapped to the code)

- **Instruction Pool**: not-yet-dispatched instructions.
- **Issue Queue**: acts like a simplified **reservation station**.
- **Execute Queue**: instructions currently consuming execution cycles.
- **Physical Register File** (`PhysRegFile`):
  - holds values (`vals[]`)
  - tracks readiness (`rdy[]`), which plays the role of “operand available / tag resolved.”
- **RAT** (`RAT`): maps `xN → pK` (architectural → physical).
- **ROB** (`rob`): tracks program order and enables **in-order retirement**.

### Pipeline order per cycle

Each cycle runs the stages in this exact order:

1. **Retire**: commit the oldest ready ROB entry to architectural state (and free old physical regs)
2. **Execute**: decrement remaining cycles; on completion, write result to physical reg + mark ROB ready
3. **Issue**: select up to `IW` ready instructions from the issue queue into the execute queue
4. **Dispatch**: rename registers, allocate ROB entry, enqueue into issue queue

### Key “knobs” in this build

These are currently compile-time constants in the simulator:

- Issue Queue capacity: `IQ_MAX = 8`
- Execute Queue capacity: `EQ_MAX = 3`
- Issue width per cycle: `IW = 2`
- Physical register count: 64 (architectural regs `x0..x31` initially map to `p0..p31`)

```mermaid
flowchart LR
  P[Instruction Pool]
  D[Dispatch / Rename]
  IQ[Issue Queue]
  IS[Issue Select]
  EX[Execute Queue]
  WB[Writeback to PhysReg + ROB ready]
  ROB[ROB / Retire Queue]
  C[Retire / Commit]

  P --> D --> IQ --> IS --> EX --> WB --> ROB --> C
```

### Register renaming (dispatch)

On dispatch, the simulator:

- Captures **source** physical registers from the current RAT.
- If the instruction has a destination register (everything except `sw` and writes to `x0`):
  - allocates a new physical register from the free list
  - records the **old physical** mapping (so it can be freed at retirement)
  - updates the RAT to point `xD → pNew`
  - marks `pNew` as **busy** until execution completes

This breaks false dependencies (WAR/WAW) and lets independent instructions run in parallel.

### Out-of-order issue

The issue stage scans the issue queue and issues **ready** instructions into execution, subject to capacity:

- `IW = 2` instructions can be issued per cycle
- execution queue size capped at `EQ_MAX = 3`

If an instruction later in the queue is ready while an older one is stalled (e.g., waiting for an operand), it can issue first — the simulator counts these as **out-of-order issues**.

### “CDB-like” writeback via physical register readiness

When an instruction completes:

- its result is written to its destination physical register (`physRF.write(...)`), which also marks it **ready**
- its ROB entry is marked ready

Any dependent instruction that references that physical register will become “operand-ready” the moment the ready bit flips (conceptually similar to Tomasulo’s result broadcast).

### Memory ordering rule (conservative)

For loads (`lw`), the simulator enforces a simple ordering constraint:

- a `lw` **cannot issue** if there exists **any older, not-yet-retired store** in the ROB

This is intentionally conservative (it models “be safe” ordering without a full store buffer / address disambiguation).

Stores (`sw`) compute address/value on completion and only update memory when they **retire**.

---

## What the output shows

Every cycle prints:

- Instruction Pool
- Issue Queue (including why an instruction is stalled)
- Execute Queue (remaining cycles)
- ROB entries (ready/not-ready, value/address)
- Architectural register file (committed state)
- RAT mapping
- Physical register file (values + Ready/Busy)
- Free list head
- Data memory contents

At the end it prints summary statistics:

- Total cycles
- Instructions retired
- Operand stalls
- Memory-order stalls
- Out-of-order issues
- IPC

---

## How to read the trace

If you’re new to OoO traces, here are the two most important patterns to look for:

1. **Rename breaks false deps**
  - In the dispatch log you’ll see things like `x1 p1->p32`.
  - This means the architectural name `x1` now points to a *new* physical register `p32`, while `p1` becomes the “old mapping” that will be freed later.

2. **Execute can be OoO, retire is in-order**
  - You may see “Out-of-order issue” messages when a younger ready instruction issues ahead of an older stalled one.
  - But retirement still happens from the ROB head only when ready, so architectural `xN=...` updates occur in program order.

---

## Notes / limitations (by design)

- No branches, no speculation, no exceptions.
- Memory is a simple map; addresses are treated as integers.
- Load ordering is conservative (any older store blocks loads).
- The simulator currently reads `program.asm` (edit `main()` if you want a different filename).

---

## Why Tomasulo matters (quick intuition)

If you only execute in order, one stalled instruction can freeze the whole pipeline.
Tomasulo’s key insight is: **separate “when I execute” from “where my result finally becomes architecturally visible.”**

- Execute as soon as operands are ready (out of order).
- Commit results in order via the ROB (precise state).

That’s exactly what this simulator is designed to demonstrate.
