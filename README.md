# SOC 3010 Operating Systems — Term Project — Team 10

A small job runner: a `client` submits shell commands to a `server`, which queues
them and hands them to `worker` processes on other machines. The server keeps a
journal (`jobs.log`) so that no accepted job is lost when it is killed and restarted.

## Team

| Role | Member |
|---|---|
| Team leader | **<LEADER NAME>** |

## Components and owners

A team of four declares all five components; the leader owns two.

| Component | Owner |
|---|---|
| Protocol and client | Ergasheva Shahzoda |
| Scheduler and policy | <LEADER NAME> |
| Worker and limits | G'afforova Jasmin |
| Durability and recovery | <LEADER NAME> |
| Operations and report | Choriyeva Sug'diyona |

(Replace `<LEADER NAME>` with the leader's name; the fourth member's name goes in
place of one of the two components the leader does not keep.)

## Layout

```
Makefile        builds server, worker, client in the root
README.md       this file
report.pdf      the report (added before upload)
src/            server.c worker.c client.c protocol.h  +  net.h, journal.h (given, unchanged)
tests/          selfcheck.sh (rows 1–13), eight.sh, hygiene.sh
```

`jobs.log` and `out/` are created by the server at run time and are not committed.

## Build and run

```
make
./server 5000                      # server: listening on port 5000
./worker <server-ip> 5000 [K]      # worker: connected to <server-ip>:5000, K=1
./client <server-ip> 5000 submit "echo hello" 10 [priority]
./client <server-ip> 5000 status T10-1
./client <server-ip> 5000 fetch  T10-1
./client <server-ip> 5000 cancel T10-1
```

The server takes an optional second argument choosing the scheduling policy:
`./server 5000 prio` (default: priority with aging), `fifo`, or `sjf`.

## Self-check

```
tests/selfcheck.sh      # runs rows 1–13 of the contract on 127.0.0.1
```
