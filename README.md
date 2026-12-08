# Concurrent Order Management in a Kitchen (Linux, C)

Operating Systems practical work. A multithreaded kitchen receives orders from a text file,
puts them in a bounded circular queue and cooks them with M cook threads that share F stoves.
Ready dishes are sent through a System V message queue to a separate counter panel process.
The optional part is implemented: the kitchen keeps live statistics in System V shared memory,
protected by a process-shared mutex, and a statistics process prints them every second.

The executable names `cozinha` (kitchen), `painel` (panel) and `estatisticas` (statistics) are the ones
required by the assignment interface. Everything else in the project is in English.

## Files

| File | Description |
|------|-------------|
| `kitchen.c` | Kitchen (executable `cozinha`): receptionist thread (producer), M cook threads (consumers), stoves, message queue, shared memory |
| `panel.c` | Counter panel (executable `painel`): separate process that reads dishes with `msgrcv` and ends with the end-of-service message |
| `statistics.c` | Optional statistics process (executable `estatisticas`): reads the shared memory every second |
| `common.h` / `common.c` | IPC keys, message structure, shared memory structure, time helpers |
| `Makefile` | Builds the three programs |
| `orders.txt` | Example orders file (10 orders) |
| `orders_short.txt` | Smaller orders file (6 short orders) |
| `orders_invalid.txt` | File with invalid lines, used to test the parser |
| `tests.sh` | Script that runs all the tests (1 to 5 of the assignment and extra robustness tests) |
| `test_results.txt`, `tests/` | Output of `tests.sh` and the full logs of each test |
| `REPORT.pdf` | Report (architecture, synchronization primitives, test results) |

## Compilation

Requirements: Linux, `gcc`, `make` (tested on Ubuntu 22.04, gcc 11.4).

```bash
make
```

or manually:

```bash
gcc -Wall -Wextra -pthread kitchen.c common.c -o cozinha
gcc -Wall -Wextra -pthread panel.c common.c -o painel
gcc -Wall -Wextra -pthread statistics.c common.c -o estatisticas
```

`make clean` removes the executables.

## Execution

```
./cozinha <orders_file> <num_cooks> <queue_capacity> <num_stoves>
./painel
./estatisticas        (optional)
```

Use three terminals. The panel must be started before the kitchen or in parallel:

| Terminal | Command |
|----------|---------|
| 1 | `./painel` |
| 2 | `./cozinha orders.txt 3 5 2` |
| 3 (optional) | `./estatisticas` |

Limits: 1-64 cooks, queue capacity 1-1000, 1-64 stoves. Invalid arguments print the usage and return 1.

- The panel ends when it receives the end-of-service message and confirms it to the kitchen.
  The kitchen only removes the message queue after this confirmation (or after 10 s if no panel is running),
  so no dish is lost even if the panel is started after the kitchen.
- The statistics process can be started before the kitchen: it waits until the shared memory exists.
  It ends by itself when the kitchen closes.
- `Ctrl+C` in the kitchen closes it in an ordered way: no more orders are read, the orders still in the queue
  are cancelled, the dishes on the stoves are finished and sent, the panel receives the end message and all
  resources are released. A second `Ctrl+C` forces the exit and still removes the IPC resources.

## Orders file format

One order per line, fields separated by `;` (order id; dish; preparation time in ms):

```
order_id;dish;preparation_time_ms
1;grilled_steak;1500
2;mixed_salad;300
3;duck_rice;2200
```

A header in the first line (any first line that starts with a letter), empty lines and lines starting with `#`
are ignored. Invalid lines (missing fields, id <= 0, negative or non-numeric time, extra fields) are reported with
the line number and skipped. Windows line endings (`\r\n`) are accepted.

## IPC resources

| Resource | Key | Created by | Removed by |
|----------|-----|-----------|------------|
| Message queue | `0x5A10` | kitchen (`msgget(key, IPC_CREAT \| 0600)`) | kitchen (`msgctl(IPC_RMID)`) |
| Shared memory | `0x5A20` | kitchen (`shmget(key, ..., IPC_CREAT \| 0600)`) | kitchen (`shmctl(IPC_RMID)`) |

Message types: `1` dish ready, `2` end of service, `3` confirmation from the panel to the kitchen.

To check that nothing is left after a run:

```bash
ipcs -q
ipcs -m
```

If a program is killed with `kill -9`, the resources can be removed by hand with
`ipcrm -Q 0x5A10` and `ipcrm -M 0x5A20` (when it starts, the kitchen also deletes old messages and an old
shared memory region with the same keys).

## Tests

```bash
chmod +x tests.sh
./tests.sh
```

| Test | Command | Expected result |
|------|---------|-----------------|
| 1 Normal load | `./cozinha orders.txt 3 5 2` | all 10 orders served and shown on the panel |
| 2 Full queue | `./cozinha orders.txt 3 1 2` | the receptionist prints `QUEUE FULL ... WAITING` and waits |
| 3 Stoves | `./cozinha orders.txt 4 5 1` | never two dishes cooking at the same time |
| 4 Residual resources | `ipcs -q` after the runs | message queue removed |
| 5 Shared memory | `ipcs -m` and the statistics process | region removed, same values as the kitchen |
| 6-11 Extra | invalid lines, invalid arguments, Ctrl+C, panel started late, statistics started first, kitchen without panel | see the report |

The program was also checked with `valgrind --leak-check=full` (no leaks), `valgrind --tool=helgrind`
(0 errors) and `-fsanitize=thread` (no data races).
