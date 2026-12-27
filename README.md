# TFTP server for Linux

[![CI](https://github.com/enesdaggg/TFTP_Server_Linux/actions/workflows/ci.yml/badge.svg)](https://github.com/enesdaggg/TFTP_Server_Linux/actions/workflows/ci.yml)

[Türkçe](README.tr.md)

A small TFTP server written in C, based on [RFC 1350](https://www.rfc-editor.org/rfc/rfc1350). It has no dependencies besides the C library.

- Clients can download and upload files in `octet` and `netascii` modes.
- Each transfer runs in its own process, up to 64 at a time.
- Lost packets are sent again after 1 second, and the wait doubles each time. A transfer is dropped after 5 unanswered attempts.
- An upload replaces the existing file only when it is complete. This needs write permission on the directory as well as on the file.

## Build

You need GCC or Clang, and CMake 3.22 or newer. The server runs on Linux 5.6 or newer.

```sh
cmake -B build
cmake --build build
sudo cmake --install build   # optional, installs to /usr/local/bin
```

## Usage

```sh
build/tftp-server [options] <directory> [port]
```

`--max-upload SIZE` refuses larger uploads. `SIZE` is in bytes, or ends with `K`, `M` or `G` (powers of 1024). It counts the bytes sent by the client, before `netascii` conversion. Without it there is no limit, and a client can fill the disk.

For example, to share `/srv/tftp` on port 6969 with uploads of up to 10 MB:

![Server terminal: a download, an upload, a missing file and a refused path outside the shared directory](docs/images/server.png)

Download and upload with curl:

```sh
curl -o firmware.bin tftp://192.168.1.20:6969/firmware.bin
curl -T switch.cfg tftp://192.168.1.20:6969/switch.cfg
```

The same session from the client side:

![Client terminal: the curl commands and their results](docs/images/client.png)

The default port is 69. Ports below 1024 normally need extra privileges. You can give the program only that permission, so you don't have to run it as root:

```sh
sudo setcap cap_net_bind_service=+ep /usr/local/bin/tftp-server
```

## Security

TFTP has no passwords and no encryption. Anyone who can reach the port can read the shared files, and can create or overwrite any file the server's user is allowed to write. Use it only on networks you trust, and share a directory made for this purpose.

Requests for paths outside the shared directory are refused, and the kernel enforces this for symbolic links too. A relative link to a file inside the directory works for downloads. Links that lead outside, absolute links, and uploads onto a link are refused. To share files from another place, use a bind mount.

## Limitations

- IPv4 only.
- Option negotiation (RFC 2347), such as `blksize` and `tsize`, is not supported. Clients that ask for it get standard 512-byte blocks.

## Development

```sh
ctest --test-dir build --output-on-failure   # needs Python 3.8 or newer
```

To run the tests with AddressSanitizer and UndefinedBehaviorSanitizer:

```sh
cmake -B build-asan -DSANITIZE=ON
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
```

The [design document](docs/design.md) explains how the parts work together, with diagrams.

| File | Contents |
| --- | --- |
| `src/main.c` | Command line and startup |
| `src/server.c` | Listening socket, one child process per request |
| `src/transfer.c` | Download and upload, timeouts and retransmission |
| `src/packet.c` | Packet parsing and building |
| `src/storage.c` | Path checks and file access |
| `src/netascii.c` | `netascii` conversion |
| `src/signals.c` | Signal handling and waiting for packets |
| `src/log.c` | Log output |
| `tests/` | End-to-end tests in Python, signal test in C |

## License

[MIT](LICENSE)
