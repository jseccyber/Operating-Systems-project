# SOC 3010 Operating Systems — Term Project
## Team 10 — Job Runner System

### 1. Project overview

A client submits shell commands to a server. The server keeps the job queue, selects the next job according to a scheduling policy, and dispatches it to a worker over TCP. The worker runs each command through `/bin/sh -c`, captures standard output and standard error, enforces the timeout, reaps the child, and reports the result. The server appends job changes to `jobs.log` so accepted jobs can be reconstructed after a server restart.

### 2. Team members

| Role | Member |
|---|---|
| Team leader | G'afforova Jasmin |
| Team member | Ergasheva Shahzoda |
| Team member | Choriyeva Sug'diyona |

### 3. Components and responsibilities

The team has three members and therefore divides all five required components among them.

| Component | Responsible member |
|---|---|
| Protocol and client | Ergasheva Shahzoda |
| Scheduler and policy | Ergasheva Shahzoda |
| Worker and limits | G'afforova Jasmin |
| Durability and recovery | G'afforova Jasmin |
| Operations and report | Choriyeva Sug'diyona |

### 4. Project structure

```text
Makefile
README.md
report.pdf
src/
  client.c
  server.c
  worker.c
  protocol.h
  net.h
  journal.h
 tests/
  selfcheck.sh
  eight.sh
  hygiene.sh
  policy_trace.sh
```

`jobs.log` and `out/` are runtime data created by the server. They are excluded by `.gitignore` and must not be committed.

### 5. Build and run

```bash
make
./server 5000
./worker <server-ip> 5000 [K]
./client <server-ip> 5000 submit "echo hello" 10 [priority]
./client <server-ip> 5000 status T10-1
./client <server-ip> 5000 fetch T10-1
./client <server-ip> 5000 cancel T10-1
```

`K` is the worker's maximum number of simultaneous jobs (default `1`). The server accepts `prio`, `fifo`, or `sjf` as an optional policy argument; the default is priority with aging.

### 6. Scheduling policies

- `prio`: highest effective priority first; each queued job gains one priority level per ten seconds of waiting, capped at 9. Equal effective priorities retain queue order.
- `fifo`: oldest queued job first.
- `sjf`: smallest submitted timeout first (the timeout is the available estimate of job length).

### 7. Tests

Run from the repository root:

```bash
tests/selfcheck.sh
tests/eight.sh
tests/hygiene.sh
tests/policy_trace.sh
```

The self-check script exercises the 13 contract rows. `policy_trace.sh` produces a real dispatch trace for priority scheduling and aging. The hygiene script reports worker zombies and before/after descriptor counts.

### 8. Submission

The eClass submission consists of the repository URL in the text field, a ZIP of the same commit, and `report.pdf` (four pages maximum). The report describes the implementation and the observed test evidence.
