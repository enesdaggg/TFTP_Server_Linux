"""End-to-end tests for tftp-server. Run with: ctest --test-dir build"""

import os
import resource
import signal
import socket
import struct
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

SERVER = os.environ.get("TFTP_SERVER", "build/tftp-server")
RRQ, WRQ, DATA, ACK, ERROR = range(1, 6)
BLOCK_SIZE = 512
MAX_TRANSFERS = 64  # server.c
RETRANSMIT_SECONDS = 1  # transfer.c: FIRST_TIMEOUT_MS


class TftpError(Exception):
    def __init__(self, code, message):
        super().__init__(f"{code}: {message}")
        self.code = code
        self.message = message


def check(condition, message):
    """Like assert, but also active under python -O."""
    if not condition:
        raise AssertionError(message)


class Client:
    """Small TFTP client that gives tests control over every packet."""

    def __init__(self, port, address="127.0.0.1"):
        self.server = (address, port)
        self.peer = None
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(3)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.sock.close()

    def request(self, opcode, name, mode="octet", extra=b""):
        packet = struct.pack("!H", opcode) + os.fsencode(name) + b"\0" + mode.encode() + b"\0"
        self.sock.sendto(packet + extra, self.server)

    def send(self, opcode, number, payload=b""):
        self.sock.sendto(struct.pack("!HH", opcode, number) + payload, self.peer)

    def receive(self):
        packet, self.peer = self.sock.recvfrom(2048)
        opcode, number = struct.unpack("!HH", packet[:4])
        if opcode == ERROR:
            check(packet.endswith(b"\0"), "ERROR message must end with 0")
            raise TftpError(number, packet[4:-1].decode())
        return opcode, number, packet[4:]

    def download(self, name, mode="octet", extra=b""):
        self.request(RRQ, name, mode, extra)
        content = bytearray()
        block = 1
        while True:
            opcode, number, data = self.receive()
            check((opcode, number) == (DATA, block), (opcode, number, block))
            content += data
            self.send(ACK, block)
            if len(data) < BLOCK_SIZE:
                return bytes(content)
            block = (block + 1) % 65536

    def upload(self, name, content, mode="octet"):
        self.request(WRQ, name, mode)
        self.expect_ack(0)
        for index in range(len(content) // BLOCK_SIZE + 1):
            block = (index + 1) % 65536
            self.send(DATA, block, content[index * BLOCK_SIZE:(index + 1) * BLOCK_SIZE])
            self.expect_ack(block)

    def expect_ack(self, block):
        opcode, number, _ = self.receive()
        check((opcode, number) == (ACK, block), (opcode, number, block))


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("0.0.0.0", 0))
        return sock.getsockname()[1]


class ServerTest(unittest.TestCase):
    file_size_limit = None
    options = ()

    def limit_file_size(self):
        limit = self.file_size_limit
        resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name).resolve()
        self.root = self.base / "srv"
        self.root.mkdir()
        self.log_path = self.base / "server.log"
        self.addCleanup(self.stop)

        # Another program can take the free port before the server does.
        for _ in range(5):
            if self.start():
                return
        self.fail(self.log())

    def start(self):
        self.port = free_port()
        with open(self.log_path, "wb") as log:
            self.process = subprocess.Popen(
                [SERVER, *self.options, str(self.root), str(self.port)],
                stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
                preexec_fn=self.limit_file_size if self.file_size_limit else None)

        deadline = time.monotonic() + 5
        while "Serving" not in self.log():
            if self.process.poll() is not None:
                self.assertIn("Address already in use", self.log())
                return False
            self.assertLess(time.monotonic(), deadline, "server did not start")
            time.sleep(0.01)
        return True

    def stop(self):
        """Stops the server like Ctrl+C does and checks for sanitizer errors."""
        if self.process.returncode is None:
            os.killpg(self.process.pid, signal.SIGINT)
            try:
                self.assertEqual(self.process.wait(timeout=10), 0, self.log())
            except subprocess.TimeoutExpired:
                os.killpg(self.process.pid, signal.SIGKILL)
                self.process.wait()
                raise
        self.assertNotIn("Sanitizer", self.log())
        self.assertNotIn("runtime error", self.log())

    def log(self):
        return self.log_path.read_text(errors="replace")

    def client(self):
        client = Client(self.port)
        self.addCleanup(client.sock.close)
        return client

    def assert_error(self, code, action, *args):
        with self.assertRaises(TftpError) as context:
            action(*args)
        self.assertEqual(context.exception.code, code, context.exception)
        return context.exception

    def wait_for_log(self, text):
        self.wait_until(lambda: text in self.log())

    def wait_for_files(self, names):
        self.wait_until(lambda: self.files() == names)

    def wait_until(self, condition):
        deadline = time.monotonic() + 5
        while not condition():
            self.assertLess(time.monotonic(), deadline, self.log())
            time.sleep(0.01)

    def files(self):
        return sorted(path.name for path in self.root.iterdir())


class DownloadTest(ServerTest):
    def test_block_boundaries(self):
        for size in (0, 1, 511, 512, 513, 1024, 5000):
            with self.subTest(size=size):
                content = os.urandom(size)
                (self.root / "file.bin").write_bytes(content)
                self.assertEqual(self.client().download("file.bin"), content)

    def test_block_number_wraps_after_32_mb(self):
        content = os.urandom(1024) * (32 * 1024 + 4)
        (self.root / "big.bin").write_bytes(content)
        self.assertEqual(self.client().download("big.bin"), content)

    def test_netascii(self):
        # The newline at byte 511 splits its CR LF pair between two blocks.
        (self.root / "text").write_bytes(b"a" * 511 + b"\nb\rc\n")
        self.assertEqual(self.client().download("text", "NetASCII"),
                         b"a" * 511 + b"\r\nb\r\0c\r\n")

    def test_options_are_ignored(self):
        (self.root / "file").write_bytes(b"x" * 600)
        self.assertEqual(self.client().download("file", extra=b"blksize\x001024\x00"), b"x" * 600)

    def test_missing_file(self):
        error = self.assert_error(1, self.client().download, "missing")
        self.assertEqual(error.message, "No such file or directory")

    def test_non_regular_files_are_refused(self):
        (self.root / "dir").mkdir()
        os.mkfifo(self.root / "fifo")
        self.assert_error(2, self.client().download, "dir")
        self.assert_error(2, self.client().download, "fifo")

    def test_duplicate_ack_is_ignored(self):
        (self.root / "file").write_bytes(b"x" * 1500)
        client = self.client()
        client.request(RRQ, "file")
        self.assertEqual(client.receive()[:2], (DATA, 1))
        client.send(ACK, 1)
        client.send(ACK, 1)
        self.assertEqual(client.receive()[:2], (DATA, 2))
        client.send(ACK, 2)
        self.assertEqual(client.receive()[:2], (DATA, 3))
        client.send(ACK, 3)

    def test_lost_ack_triggers_retransmission(self):
        (self.root / "file").write_bytes(b"hello")
        client = self.client()
        client.sock.settimeout(RETRANSMIT_SECONDS + 3)
        client.request(RRQ, "file")
        first = client.receive()
        self.assertEqual(client.receive(), first)
        client.send(ACK, 1)

    def test_packets_from_other_ports_are_ignored(self):
        (self.root / "file").write_bytes(b"x" * 600)
        client, stranger = self.client(), self.client()
        client.request(RRQ, "file")
        client.receive()
        stranger.peer = client.peer
        stranger.send(ERROR, 0, b"stop\0")
        client.send(ACK, 1)
        self.assertEqual(client.receive()[:2], (DATA, 2))
        client.send(ACK, 2)

    def test_ack_with_extra_bytes_is_refused(self):
        (self.root / "file").write_bytes(b"x" * 600)
        client = self.client()
        client.request(RRQ, "file")
        client.receive()
        client.send(ACK, 1, b"extra")
        self.assert_error(4, client.receive)

    def test_active_transfer_limit(self):
        (self.root / "file").write_bytes(b"data")
        clients = [self.client() for _ in range(MAX_TRANSFERS)]
        for client in clients:
            client.request(RRQ, "file")
            client.receive()
        extra = self.client()
        extra.sock.settimeout(0.3)
        extra.request(RRQ, "file")
        with self.assertRaises(socket.timeout):
            extra.receive()
        for client in clients:
            client.send(ACK, 1)

    def test_simultaneous_clients(self):
        (self.root / "file").write_bytes(b"data")
        waiting = self.client()
        waiting.request(RRQ, "file")
        waiting.receive()
        self.assertEqual(self.client().download("file"), b"data")
        waiting.send(ACK, 1)


class UploadTest(ServerTest):
    def test_block_boundaries(self):
        for size in (0, 1, 512, 513, 5000):
            with self.subTest(size=size):
                content = os.urandom(size)
                self.client().upload("new.bin", content)
                self.assertEqual((self.root / "new.bin").read_bytes(), content)
        self.assertEqual(self.files(), ["new.bin"])

    def test_netascii(self):
        self.client().upload("text", b"a" * 511 + b"\r\nb\r\0c\r\n\r", "netascii")
        self.assertEqual((self.root / "text").read_bytes(), b"a" * 511 + b"\nb\rc\n\r")

    def test_overwrite_keeps_permissions(self):
        target = self.root / "file"
        target.write_bytes(b"old")
        target.chmod(0o640)
        self.client().upload("file", b"new")
        self.assertEqual(target.read_bytes(), b"new")
        self.assertEqual(target.stat().st_mode & 0o777, 0o640)

    def test_upload_to_symlink_is_refused(self):
        (self.root / "file").write_bytes(b"old")
        (self.root / "link").symlink_to("file")
        self.assert_error(2, self.client().upload, "link", b"new")
        self.assertTrue((self.root / "link").is_symlink())
        self.assertEqual((self.root / "file").read_bytes(), b"old")

    def test_upload_into_subdirectory(self):
        (self.root / "sub").mkdir()
        (self.root / "dirlink").symlink_to("sub")
        self.client().upload("sub/a", b"1")
        self.client().upload("dirlink/b", b"2")
        self.assertEqual((self.root / "sub" / "a").read_bytes(), b"1")
        self.assertEqual((self.root / "sub" / "b").read_bytes(), b"2")
        self.assert_error(1, self.client().upload, "missing/a", b"1")
        self.assert_error(2, self.client().upload, "sub/", b"1")

    @unittest.skipIf(os.geteuid() == 0, "root ignores file permissions")
    def test_permission_change_during_upload_is_respected(self):
        for exists_at_start in (True, False):
            with self.subTest(exists_at_start=exists_at_start):
                target = self.root / f"file-{exists_at_start}"
                if exists_at_start:
                    target.write_bytes(b"precious")
                client = self.client()
                client.request(WRQ, target.name)
                client.expect_ack(0)
                target.write_bytes(b"precious")
                target.chmod(0o444)
                client.send(DATA, 1, b"new")
                self.assert_error(2, client.receive)
                self.assertEqual(target.read_bytes(), b"precious")

    def test_finished_uploads_do_not_use_up_the_limit(self):
        for index in range(MAX_TRANSFERS + 6):
            self.client().upload(f"file{index}", b"data")

    def test_dangling_symlink_is_refused(self):
        (self.root / "link").symlink_to("../missing")
        self.assert_error(2, self.client().upload, "link", b"new")
        self.assertTrue((self.root / "link").is_symlink())

    def test_oversized_data_is_refused(self):
        (self.root / "file").write_bytes(b"precious")
        client = self.client()
        client.request(WRQ, "file")
        client.expect_ack(0)
        client.send(DATA, 1, b"x" * 1024)
        self.assert_error(4, client.receive)
        self.wait_for_files(["file"])
        self.assertEqual((self.root / "file").read_bytes(), b"precious")

    @unittest.skipIf(os.geteuid() == 0, "root ignores file permissions")
    def test_read_only_file_is_refused(self):
        target = self.root / "file"
        target.write_bytes(b"old")
        target.chmod(0o444)
        self.assert_error(2, self.client().upload, "file", b"new")
        self.assertEqual(target.read_bytes(), b"old")

    def test_aborted_upload_keeps_original(self):
        (self.root / "file").write_bytes(b"precious")
        client = self.client()
        client.request(WRQ, "file")
        client.expect_ack(0)
        client.send(DATA, 1, b"x" * BLOCK_SIZE)
        client.expect_ack(1)
        client.send(ERROR, 0, b"cancelled\0")
        self.wait_for_log("cancelled")
        self.assertEqual((self.root / "file").read_bytes(), b"precious")
        self.wait_for_files(["file"])

    def test_shutdown_removes_partial_upload(self):
        client = self.client()
        client.request(WRQ, "file")
        client.expect_ack(0)
        self.assertEqual(len(self.files()), 1)
        self.stop()
        self.assertEqual(self.files(), [])
        self.assert_error(0, client.receive)

    def test_sigterm_to_parent_stops_transfers(self):
        client = self.client()
        client.request(WRQ, "file")
        client.expect_ack(0)
        self.process.terminate()
        self.assertEqual(self.process.wait(timeout=5), 0)
        self.assertEqual(self.files(), [])
        self.assert_error(0, client.receive)

    def test_duplicate_data_is_acknowledged_once_more(self):
        client = self.client()
        client.request(WRQ, "file")
        client.expect_ack(0)
        for block, data in ((1, b"a" * BLOCK_SIZE), (2, b"end")):
            client.send(DATA, block, data)
            client.expect_ack(block)
            client.send(DATA, block, data)
            client.expect_ack(block)
        self.assertEqual((self.root / "file").read_bytes(), b"a" * BLOCK_SIZE + b"end")

    def test_final_ack_is_repeated_for_slow_clients(self):
        client = self.client()
        client.upload("file", b"data")
        time.sleep(6)  # curl repeats a packet after 5 seconds
        client.send(DATA, 1, b"data")
        client.expect_ack(1)

    def test_invalid_mode_does_not_touch_file(self):
        (self.root / "file").write_bytes(b"precious")
        for mode in ("mail", "bogus"):
            self.assert_error(4, self.client().upload, "file", b"new", mode)
        self.assertEqual((self.root / "file").read_bytes(), b"precious")


class FileSizeLimitTest(ServerTest):
    file_size_limit = 64 * 1024

    def test_failed_write_is_reported_and_cleaned_up(self):
        (self.root / "file").write_bytes(b"precious")
        self.assert_error(3, self.client().upload, "file", b"x" * 200_000)
        self.wait_for_files(["file"])
        self.assertEqual((self.root / "file").read_bytes(), b"precious")


class UploadLimitTest(ServerTest):
    options = ("--max-upload", "1K")

    def test_upload_limit(self):
        self.client().upload("exact", b"x" * 1024)
        self.assert_error(3, self.client().upload, "big", b"x" * 1025)
        self.wait_for_files(["exact"])


class RequestTest(ServerTest):
    def test_symlinks_cannot_leave_root(self):
        outside = self.base / "outside"
        outside.mkdir()
        (outside / "file").write_bytes(b"secret")
        (self.root / "file").write_bytes(b"public")
        (self.root / "inside").symlink_to("file")
        (self.root / "relative").symlink_to("../outside/file")
        (self.root / "absolute").symlink_to(outside / "file")
        (self.root / "dir").symlink_to(outside)
        self.assertEqual(self.client().download("inside"), b"public")
        for name in ("relative", "absolute", "dir/file"):
            with self.subTest(name=name):
                self.assert_error(2, self.client().download, name)
                self.assert_error(2, self.client().upload, name, b"x")
        self.assertEqual((outside / "file").read_bytes(), b"secret")

    def test_reply_comes_from_requested_address(self):
        (self.root / "file").write_bytes(b"data")
        client = Client(self.port, "127.0.0.2")
        self.addCleanup(client.sock.close)
        self.assertEqual(client.download("file"), b"data")
        self.assertEqual(client.peer[0], "127.0.0.2")

    def test_broadcast_is_ignored(self):
        client = Client(self.port, "127.255.255.255")
        self.addCleanup(client.sock.close)
        client.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        client.sock.settimeout(0.3)
        client.request(RRQ, "file")
        with self.assertRaises(socket.timeout):
            client.receive()

    def test_paths_outside_root_are_refused(self):
        sibling = self.base / "srv-secret"
        sibling.mkdir()
        (sibling / "file").write_bytes(b"secret")
        names = ("../srv-secret/file", "x/../../srv-secret/file", "..", "a/..",
                 str(sibling / "file"), "/etc/passwd", str(self.root))
        for name in names:
            with self.subTest(name=name):
                self.assert_error(2, self.client().download, name)
                self.assert_error(2, self.client().upload, name, b"x")
        self.assertEqual((sibling / "file").read_bytes(), b"secret")

    def test_paths_inside_root(self):
        (self.root / "sub").mkdir()
        (self.root / "sub" / "a..b").write_bytes(b"data")
        for name in ("sub/a..b", "./sub/a..b", str(self.root / "sub" / "a..b")):
            with self.subTest(name=name):
                self.assertEqual(self.client().download(name), b"data")

    def test_malformed_requests(self):
        packets = (b"", b"\0", b"\0\1", b"\0\1\0\0", b"\0\1file", b"\0\1file\0", b"\0\1file\0octet",
                   b"\0\1\0octet\0", b"\0\3\0\1data", b"\0\x09file\0octet\0", b"\0\1" + b"a" * 600,
                   b"\0\1file\0octet\0" + b"x" * 500, b"\0\1file\0octet\0" + b"x" * 900)
        for packet in packets:
            with self.subTest(packet=packet[:20]):
                client = self.client()
                client.sock.sendto(packet, client.server)
                self.assert_error(4, client.receive)

    def test_error_packet_gets_no_reply(self):
        client = self.client()
        client.sock.settimeout(0.3)
        client.sock.sendto(b"\0\5\0\0oops\0", client.server)
        with self.assertRaises(socket.timeout):
            client.receive()

    def test_control_characters_are_not_logged(self):
        self.assert_error(1, self.client().download, "a\x1b[31m\nb")
        self.assertIn('"a?[31m?b"', self.log())


class CommandLineTest(unittest.TestCase):
    def run_server(self, *args):
        return subprocess.run([SERVER, *args], capture_output=True, text=True, timeout=5)

    def test_help(self):
        result = self.run_server("--help")
        self.assertEqual(result.returncode, 0)
        self.assertIn("Usage:", result.stdout)

    def test_invalid_arguments(self):
        for args in ((), ("/", "0"), ("/", "65536"), ("/", "69abc"), ("/", ""),
                     ("/missing-directory", "6969"), ("/", "6969", "extra"), ("--unknown", "/"),
                     ("-m", "0", "/"), ("-m", "-1", "/"), ("-m", "5X", "/"), ("-m", "5MB", "/"),
                     ("-m", "99999999999G", "/")):
            with self.subTest(args=args):
                result = self.run_server(*args)
                self.assertEqual(result.returncode, 1)
                self.assertNotEqual(result.stderr, "")


if __name__ == "__main__":
    unittest.main()
