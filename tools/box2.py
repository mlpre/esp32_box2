"""Local, physically authorised BOX2 client. Uses one connection per session."""
import argparse
import socket
import threading
import time

from serial import Serial
from serial.tools.list_ports import comports

HOTSPOT_IP = "192.168.4.1"
HOTSPOT_PORT = 8765
APPROVAL_SECONDS = 60


def add_transport_options(parser):
    """Keep USB the default for both the command line and the MCP server."""
    target = parser.add_mutually_exclusive_group()
    target.add_argument("--port", help="USB CDC port (default: detect BOX2)")
    target.add_argument("--wifi", action="store_const", dest="host", const=HOTSPOT_IP,
                        help="connect directly to the BOX2 hotspot")
    target.add_argument("--host", choices=[HOTSPOT_IP], help="explicit BOX2 hotspot address")


def find_port(requested=None):
    matches = [p.device for p in comports()
               if (p.vid, p.pid) == (0x303A, 0x4005)
               and (p.serial_number or "").startswith("BOX2")
               and (not requested or p.device.lower() == requested.lower())]
    if len(matches) != 1:
        raise RuntimeError("Connect one BOX2 in HID mode (Q), or specify --port COMx")
    return matches[0]


class Controller:
    def __init__(self, port=None, host=None):
        self.lock = threading.RLock()
        self.stop_event = threading.Event()
        self.worker = None
        self.sid = self.seq = 0
        self.error = None
        self.socket = None
        self.source = "WIFI" if host is not None else "USB"
        if host is not None:
            if port is not None or host != HOTSPOT_IP:
                raise ValueError(f"Wi-Fi requires the BOX2 address {HOTSPOT_IP} and no USB port")
            self.socket = socket.create_connection((HOTSPOT_IP, HOTSPOT_PORT), timeout=4)
            try:
                self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.socket.settimeout(1.5)
                self.stream = self.socket.makefile("rb")
            except BaseException:
                self.socket.close()
                raise
        else:
            self.stream = Serial(find_port(port), 115200, timeout=1, write_timeout=1)
            time.sleep(.12)
            self.stream.reset_input_buffer()

    def exchange(self, line):
        with self.lock:
            data = (line + "\n").encode("ascii")
            if self.socket:
                self.socket.sendall(data)
            else:
                self.stream.write(data)
            response = self.stream.readline(192)
            if not response.endswith(b"\n"):
                raise ConnectionError("BOX2 response timeout")
            return response.decode("ascii").strip()

    def status(self):
        with self.lock:
            start = time.perf_counter()
            result = self.exchange("STATUS").split(" ", 7)
            end = time.perf_counter()
            if len(result) != 8 or result[:2] != ["BOX2", "1"]:
                raise RuntimeError("Not a BOX2 v1 response")
            self.offset = int(result[2]) - (start + end) * 500
            return dict(owner=result[3], pending=result[4], ticket=int(result[5]),
                        network=result[6], reason=result[7], rtt_ms=round((end-start)*1000, 2))

    def claim(self):
        if self.worker:
            raise RuntimeError("Close the existing session first")
        answer = self.exchange("CLAIM")
        if not answer.startswith("WAIT "):
            raise RuntimeError(answer)
        ticket = int(answer.split()[1])
        until = time.monotonic() + APPROVAL_SECONDS
        while time.monotonic() < until:
            time.sleep(.08)
            state = self.status()
            if state["ticket"] != ticket:
                break
            if state["owner"] == self.source:
                self.sid = ticket
                self.send("PING")
                self.worker = threading.Thread(target=self._heartbeat, daemon=True)
                self.worker.start()
                return
        raise TimeoutError("Physical authorisation cancelled or expired")

    def _heartbeat(self):
        try:
            while not self.stop_event.wait(.10):
                self.send("PING")
                if self.seq % 50 == 0:
                    self.status()
        except Exception as exc:
            self.error = str(exc)
            self.stop_event.set()

    def send(self, verb, *args):
        with self.lock:
            if not self.sid or self.stop_event.is_set():
                raise RuntimeError(self.error or "No active control grant")
            expiry = int(time.perf_counter()*1000 + self.offset + 250)
            line = " ".join(map(str, (verb, self.sid, self.seq + 1, expiry, *args)))
            for _ in range(16):
                answer = self.exchange(line)
                if answer == "OK":
                    self.seq += 1
                    return
                if answer != "RETRY":
                    raise RuntimeError(answer)
                time.sleep(.003)
            raise TimeoutError("HID busy")

    def keys(self, usages, modifiers=0, duration=80):
        if len(usages) > 6 or not all(4 <= code <= 115 for code in usages):
            raise ValueError("Up to 6 keyboard usages in the range 4..115")
        if not 0 <= modifiers <= 255 or not 1 <= duration <= 2000:
            raise ValueError("Invalid modifier or duration")
        self.send("K", duration, modifiers, *usages)

    def mouse(self, x=0, y=0, buttons=0, wheel=0, duration=80):
        if not 0 <= buttons <= 7 or not 1 <= duration <= 2000:
            raise ValueError("Invalid button mask or duration")
        if max(abs(x), abs(y), abs(wheel)) > 127:
            raise ValueError("Relative motion must be in -127..127")
        self.send("M", duration, buttons, x, y, wheel)

    def close(self):
        self.stop_event.set()
        try:
            if self.worker:
                self.worker.join(timeout=2)
            if self.sid:
                self.exchange("STOP")
        except OSError:
            pass
        finally:
            self.stream.close()
            if self.socket:
                self.socket.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def main():
    parser = argparse.ArgumentParser(description="Read BOX2 status without requesting control.")
    add_transport_options(parser)
    parser.add_argument("cmd", choices=["status"])
    args = parser.parse_args()
    try:
        with Controller(args.port, args.host) as board:
            print(board.status())
    except (OSError, ValueError, RuntimeError) as exc:
        parser.exit(1, f"BOX2: {exc}\n")


if __name__ == "__main__":
    main()
