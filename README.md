# SOC 3010 Operating Systems — Term Project
## Team 10 — Job Runner System

### 1. Project Overview

For this project, we developed a small job runner system where clients can send shell commands to a server. The server receives the jobs, places them in a queue, and assigns them to available worker processes running on other machines.

The server also saves job information in a journal file called `jobs.log`. This helps the server recover accepted jobs if it stops unexpectedly and is started again.

### 2. Team Members

| Role | Member |
|---|---|
| Team leader | G'afforova Jasmin |
| Team member | Ergasheva Shahzoda |
| Team member | Choriyeva Sug'diyona |

### 3. Components and Responsibilities

The project is divided into five main components. Responsibilities are shared among the three team members.

| Component | Responsible member |
|---|---|
| Protocol and client | Ergasheva Shahzoda |
| Scheduler and policy | Ergasheva Shahzoda |
| Worker and limits | G'afforova Jasmin |
| Durability and recovery | G'afforova Jasmin |
| Operations and report | Choriyeva Sug'diyona |

Each member works on their assigned components. We also work together on testing and connecting all parts of the system.

### 4. Project Structure

```text
Team10/
│
├── Makefile
├── README.md
├── report.pdf
│
├── src/
│   ├── server.c
│   ├── worker.c
│   ├── client.c
│   ├── protocol.h
│   ├── net.h
│   └── journal.h
│
└── tests/
    ├── selfcheck.sh
    ├── eight.sh
    └── hygiene.sh
```

The `Makefile` is used to compile the server, worker, and client programs.

The `src/` directory contains the main source code and header files. The `tests/` directory contains scripts used to check the project.

The server creates `jobs.log` and the `out/` directory when it runs. These files are generated during execution and are not included in the Git repository.

### 5. Building and Running

To compile the project, run:

```bash
make
```

Start the server:

```bash
./server 5000
```

Start a worker:

```bash
./worker <server-ip> 5000 [K]
```

`K` specifies the number of job slots available to the worker.

Submit a job:

```bash
./client <server-ip> 5000 submit "echo hello" 10 [priority]
```

Check job status:

```bash
./client <server-ip> 5000 status T10-1
```

Fetch the job output:

```bash
./client <server-ip> 5000 fetch T10-1
```

Cancel a job:

```bash
./client <server-ip> 5000 cancel T10-1
```

### 6. Scheduling Policies

The server supports three scheduling policies.

Start the server with the default policy:

```bash
./server 5000
```

Other available policies:

```bash
./server 5000 fifo
./server 5000 sjf
./server 5000 prio
```

The policies determine the order in which submitted jobs are selected for execution. The default policy uses priority scheduling with aging.

### 7. Testing

We use the provided scripts to test the project.

Run the main self-check:

```bash
tests/selfcheck.sh
```

This checks rows 1–13 of the project contract using the local machine (`127.0.0.1`).

Additional tests:

```bash
tests/eight.sh
tests/hygiene.sh
```

These scripts are used to check additional functionality and project hygiene.

### 8. Submission

The project submission includes the source code, Makefile, README, test scripts, and final report (`report.pdf`).

All team members contribute to testing and integration to make sure the different components work together correctly.
