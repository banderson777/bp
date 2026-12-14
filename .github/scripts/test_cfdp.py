"""Verify a Class 1 CF file crosses two independent BPNode software buses."""
from contextlib import ExitStack
from functools import reduce
import operator
import os
from pathlib import Path
import socket
import struct
import subprocess
import time


def stop(process):
    """Stop only the test child, even after a failed startup or transfer."""
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def send(sock, port, mid, code, payload):
    """Encode the native little-endian payload under a CCSDS command header."""
    command = bytearray(struct.pack(">HHHBB", mid, 0xc000, len(payload) + 1, code, 0))
    command.extend(payload)
    command[7] = reduce(operator.xor, command, 255)
    sock.sendto(command, ("127.0.0.1", port))


def transfer():
    """Require command receipts and exact delivery to an initially empty RX file system."""
    data = os.urandom(1024)
    target = Path("rx/cf/testdata.bin")
    if target.exists():
        raise FileExistsError(target)
    Path("tx/cf/testdata.bin").write_bytes(data)
    peers = {"tx": 1234, "rx": 1235}
    children = {}

    def wait_for(condition, stage):
        """Fail at the first dead process or missing observable milestone."""
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            for side, child in children.items():
                if child.poll() is not None:
                    raise RuntimeError(f"{side} exited during {stage}")
            if condition():
                return
            time.sleep(0.1)
        raise TimeoutError(stage)

    def logged(side, message):
        """Check line-buffered cFE events without depending on fixed startup sleeps."""
        return message in Path(side, "console.log").read_text(errors="replace")

    with ExitStack() as stack:
        sock = stack.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        for side in peers:
            log = stack.enter_context(Path(side, "console.log").open("wb"))
            children[side] = subprocess.Popen(
                ["stdbuf", "-oL", "-eL", "./core-" + side], cwd=side,
                stdout=log, stderr=subprocess.STDOUT)
            stack.callback(stop, children[side])
        for side, port in peers.items():
            for marker in ("BPNode Initialized", "CF Initialized", "entering OPERATIONAL state",
                           f"CI_LAB listening on UDP port: {port}"):
                wait_for(lambda: logged(side, marker), side + " " + marker)
            for code, action in ((29, "setup"), (30, "start")):
                send(sock, port, 0x1838, code, struct.pack("<I", 0))
                event = f"Successful contact-{action} directive for contact ID = 0"
                wait_for(lambda: logged(side, event), side + " " + event)
        # CF compatibility command 2, class 1, keep source, channel 0, uint32 entity 2.
        name = b"/cf/testdata.bin"
        send(sock, 1234, 0x18B3, 2, struct.pack("<BBBBI64s64s", 0, 1, 0, 0, 2, name, name))
        wait_for(lambda: target.is_file() and target.read_bytes() == data, "CFDP delivery")
        print("Class 1 delivery verified, 1024 bytes identical")


if __name__ == "__main__":
    try:
        transfer()
    except Exception:
        for log in Path(".").glob("*/console.log"):
            print(log, *log.read_text(errors="replace").splitlines()[-70:], sep="\n")
        raise
