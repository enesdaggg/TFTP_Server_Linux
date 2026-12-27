# Software design document

This document explains how the TFTP server works and why it is built this way. Read it before changing the code. For installation and usage, see the [README](../README.md).

## Purpose and scope

The server shares one directory over TFTP. Clients can download files from it and upload files to it. The protocol is [RFC 1350](https://www.rfc-editor.org/rfc/rfc1350), with the corrections from [RFC 1123, section 4.2](https://www.rfc-editor.org/rfc/rfc1123#section-4.2).

Goals, most important first:

1. A failed transfer never damages an existing file.
2. A client cannot name a file outside the shared directory.
3. One slow or broken client does not block the others.
4. The code stays small enough to read in one sitting.

IPv6, option negotiation (RFC 2347) and user accounts are out of scope.

## Overview

```mermaid
flowchart LR
    C1[Client A] <-->|UDP| T1
    C2[Client B] <-->|UDP| T2
    C1 -.->|first request| P
    C2 -.->|first request| P
    subgraph Server
        P[Parent process<br>port 69] -->|fork| T1[Child process<br>random port]
        P -->|fork| T2[Child process<br>random port]
    end
    T1 <--> D[(Shared directory)]
    T2 <--> D
```

The parent process only receives requests. For each valid request it starts a child process, which handles that one transfer and exits. The child uses a new socket with a random port. RFC 1350 calls this port the transfer identifier (TID): the client sends all later packets there, so the main port stays free for new requests.

## Modules

Arrows mean "uses".

```mermaid
flowchart TD
    main --> server
    main --> signals
    server --> transfer
    server --> packet
    server --> signals
    server --> log
    transfer --> packet
    transfer --> storage
    transfer --> netascii
    transfer --> signals
    transfer --> log
```

| Module | Job | Knows nothing about |
| --- | --- | --- |
| `main` | Reads the command line, enters the shared directory, starts the server | Packets, files |
| `server` | Receives requests, starts, counts and stops child processes | File contents |
| `transfer` | Runs one download or upload, including retransmission | Other transfers |
| `packet` | Converts between bytes and packet fields | Sockets, files |
| `storage` | Checks paths, opens files, replaces files safely | The network |
| `netascii` | Converts line endings | Packets |
| `signals` | Waits for packets and signals at the same time | TFTP |
| `log` | Prints one line per event | TFTP |

## Packets

All two-byte numbers are big-endian. A packet is at most 516 bytes: a 4-byte header and 512 bytes of data.

| Packet | Opcode | Fields after the opcode | Used for |
| --- | --- | --- | --- |
| RRQ | 1 | file name, 0, mode, 0 | Request to download |
| WRQ | 2 | file name, 0, mode, 0 | Request to upload |
| DATA | 3 | block number, 0 to 512 bytes | One block of the file |
| ACK | 4 | block number | Confirms a block |
| ERROR | 5 | error code, message, 0 | Ends the transfer |

A DATA packet with fewer than 512 bytes is the last one. If the file size is a multiple of 512, the last packet is empty. Block numbers start at 1 and return to 0 after 65535, which allows files over 32 MB.

## Handling a request

`handle_packet()` in [server.c](../src/server.c) decides what to do with each packet on the main port.

```mermaid
flowchart TD
    A[Packet arrives] --> B{Broadcast or<br>ERROR packet?}
    B -->|yes| X[Ignore]
    B -->|no| C{Valid RRQ or WRQ,<br>at most 512 bytes?}
    C -->|no| E[Send ERROR 4]
    C -->|yes| D{Process limit<br>reached?}
    D -->|yes| Y[Drop, client will retry]
    D -->|no| F[fork]
    F --> G[Child: new socket,<br>check path, run transfer]
    F --> H[Parent: wait for<br>next packet]
```

There can be 64 active transfers. A child that has finished an upload stays for 15 seconds to repeat the last ACK, and it no longer counts as active. It reports this through a flag in shared memory. All children together are limited to 256.

The child sends from the address that the client used. On a machine with several IP addresses, the system could otherwise pick another one, and the client would ignore the reply.

## Download

```mermaid
sequenceDiagram
    participant C as Client
    participant P as Parent (port 69)
    participant S as Child (random port)
    C->>P: RRQ "file"
    P->>S: fork
    S->>C: DATA 1 (512 bytes)
    C->>S: ACK 1
    S--xC: DATA 2 (lost)
    Note over S: no answer for 1 second
    S->>C: DATA 2 (again)
    C->>S: ACK 2
    S->>C: DATA 3 (100 bytes, last)
    C->>S: ACK 3
    Note over S: exits
```

## Upload

```mermaid
sequenceDiagram
    participant C as Client
    participant P as Parent (port 69)
    participant S as Child (random port)
    participant F as Shared directory
    C->>P: WRQ "file"
    P->>S: fork
    S->>F: create temporary file
    S->>C: ACK 0
    C->>S: DATA 1 (512 bytes)
    S->>F: write
    S->>C: ACK 1
    C->>S: DATA 2 (100 bytes, last)
    S->>F: write, sync to disk, rename to "file"
    S->>C: ACK 2
    Note over S: stays 15 seconds in case ACK 2 was lost
```

The file gets its final name before the last ACK is sent. The data is also written to the disk with `fsync()` first, so late write errors are noticed. When a client sees that ACK, its file is stored. If the disk is full, the client gets an ERROR packet instead.

## Retransmission

Downloads and uploads share one function, `exchange()` in [transfer.c](../src/transfer.c). It sends a packet and waits for the matching answer: ACK *n* for DATA *n*, or DATA *n*+1 for ACK *n*.

```mermaid
flowchart TD
    A[Send packet] --> W[Wait for an answer]
    W -->|expected answer| S([Success])
    W -->|old ACK| I[Ignore it] --> W
    W -->|old DATA| R[Send ACK again] --> W
    W -->|timeout| T{Sent 5 times?}
    T -->|no, double the wait| A
    T -->|yes| F([Failed])
    W -->|ERROR, invalid packet<br>or server is stopping| F
```

The waits are 1, 2, 4, 8 and 16 seconds, so a silent client is dropped after 31 seconds.

An old ACK must not cause a new DATA packet. If it did, one duplicated packet would make both sides send every following block twice. RFC 1123 calls this the Sorcerer's Apprentice Syndrome.

## File storage

### Path rules

The parent changes into the shared directory at startup, and `storage_resolve()` turns each requested name into a relative path. Assuming the shared directory is `/srv/tftp`:

| Requested name | Result |
| --- | --- |
| `boot/image.bin` | Accepted |
| `/srv/tftp/boot/image.bin` | Accepted, same file as above |
| `/etc/passwd` | Refused, outside the directory |
| `/srv/tftp-secret/a` | Refused, only the beginning of the name matches |
| `boot/../../a` | Refused, any `..` part is refused |

This check looks only at the text of the name. The kernel then enforces the same rule for the real location of the file: every path is opened with `openat2()` and `RESOLVE_BENEATH`, which fails if any part, including a symbolic link, leaves the directory.

| Symbolic link | Download | Upload onto it |
| --- | --- | --- |
| Relative, target inside the directory | Works | Refused |
| Target outside, or absolute | Refused | Refused |

### Replacing a file

```mermaid
flowchart TD
    A[WRQ accepted] --> P{May the target<br>be written?}
    P -->|no| X[Send ERROR]
    P -->|yes| B[Create private temporary file<br>in the same directory]
    B --> C[Write blocks]
    C --> D{All blocks<br>received?}
    D -->|yes| K{Target still<br>writable?}
    K -->|yes| E[Set permissions, sync, rename]
    K -->|no| G
    E --> F[New file is in place]
    D -->|error, timeout or stop| G[Delete temporary file]
    G --> H[Old file is unchanged]
```

`rename()` replaces the old file in a single step, so other programs see either the old file or the new one. The same step makes two simultaneous uploads of one file safe: the one that finishes last wins.

The target is checked again at the end because its permissions can change during a long upload. A very short gap remains between this check and `rename()`, because Linux has no call that does both. A new file never overwrites one that appeared in that gap.

All steps use the already opened directory. If someone moves that directory during an upload, the file goes to its new place, even outside the shared directory.

The new file keeps the permissions of the old one. It also keeps the owner and group if the server is allowed to set them, which usually means running as root. Otherwise:

- If the owner cannot be kept, the file belongs to the server's user, who can read and write it.
- If the group cannot be kept, the new group gets only the permissions that everyone else has.

## Signals and shutdown

SIGINT, SIGTERM and SIGCHLD are blocked almost all the time. They are let in only inside `signals_wait_readable()`, which returns when a packet or a signal arrives. No other code has to expect an interruption, and a signal cannot get lost just before the wait starts.

```mermaid
sequenceDiagram
    participant U as User or systemd
    participant P as Parent
    participant S as Child
    participant C as Client
    U->>P: SIGINT or SIGTERM
    P->>S: SIGTERM
    S->>C: ERROR "Server is shutting down"
    Note over S: deletes temporary file, exits
    S-->>P: SIGCHLD
    Note over P: exits after the last child
```

SIGPIPE and SIGXFSZ are ignored. Without this, a closed log pipe or a file size limit would kill the process before it could clean up.

## Errors sent to clients

| TFTP code | Sent when |
| --- | --- |
| 0 Not defined | Any other system error, or the server is stopping |
| 1 File not found | The file or its directory does not exist |
| 2 Access violation | No permission, not a regular file, or outside the shared directory |
| 3 Disk full | Disk, quota or upload size limit reached |
| 4 Illegal operation | Broken request, unsupported mode or invalid packet |
| 6 File exists | Another program created the file in the last moment of an upload |

ERROR packets are sent once and are never confirmed. If one is lost, the client times out.

## Security

TFTP has no authentication, so the design assumes that any client may be hostile.

| Threat | Protection |
| --- | --- |
| Reading or writing outside the directory | Path rules above, enforced by the kernel |
| Filling the disk with a large upload | `--max-upload` |
| Many requests with fake source addresses | At most 64 active transfers and 256 child processes |
| Another machine sending packets into a transfer | The child's socket is connected, so the kernel drops packets from other addresses |
| Fake log lines or terminal codes in file names | Control characters are printed as `?` |
| Broken or oversized packets | Lengths are checked before a field is used; a DATA or ACK packet of the wrong size ends the transfer |

A client can still overwrite any file the server may write, and many uploads together can fill the disk. Use a separate partition or a quota if that matters.

## Design decisions

**Processes instead of threads or an event loop.** A child process can use simple blocking code, and a crash affects one transfer. Starting a process costs more than starting a thread, but this is small next to the network delays of TFTP.

**Temporary file for uploads.** Writing directly to the target would be shorter, but a lost connection would leave half a file. The cost is that the server needs write permission on the directory as well as on the file.

**`openat2()` instead of checking paths in the program.** A check in the program can be outdated by the time the file is opened. The kernel checks and opens in one step. The cost is that the server needs Linux 5.6 or newer; it says so and exits on older systems.

**Unknown options are ignored.** RFC 2347 allows this, and clients then use 512-byte blocks. Large files transfer more slowly as a result. Support for `blksize` and `tsize` would mostly affect `packet.c` and `transfer.c`.

## Tests

[test_server.py](../tests/test_server.py) starts the real program and talks to it over UDP. Its small client can send any packet, including wrong, repeated and oversized ones. [test_signals.c](../tests/test_signals.c) covers one case that is hard to trigger from outside: a signal that arrives while packets are already waiting.

CI builds with GCC and Clang, each with and without AddressSanitizer and UndefinedBehaviorSanitizer.
