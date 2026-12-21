"""BOX2 USB and Wi-Fi stdio MCP server."""
import argparse
import atexit
from threading import RLock

from mcp.server.fastmcp import FastMCP
from box2 import Controller, add_transport_options

mcp = FastMCP("BOX2")
guard = RLock()
active = None
target = {}


@mcp.tool()
def box2_status() -> dict:
    """Read the device status without starting a control session."""
    with guard:
        if active:
            result = active.status()
        else:
            with Controller(**target) as client:
                result = client.status()
        result.pop("ticket", None)
        return result


@mcp.tool()
def box2_request() -> str:
    """Open a BOX2 session immediately. Optional before the first keyboard or mouse report."""
    with guard:
        connected()
        return "Session active. Call box2_stop when finished."


def connected():
    global active
    if active is None:
        device = Controller(**target)
        try:
            device.claim()
        except BaseException:
            device.close()
            raise
        active = device
    return active


@mcp.tool()
def box2_keys(usages: list[int], modifiers: int = 0, duration_ms: int = 80) -> str:
    """Send a USB HID keyboard state with up to 6 usages and a positive duration in ms."""
    with guard:
        connected().keys(usages, modifiers, duration_ms)
        return "Report queued"


@mcp.tool()
def box2_mouse(dx: int = 0, dy: int = 0, buttons: int = 0,
               wheel: int = 0, duration_ms: int = 80) -> str:
    """Send relative motion and complete button state. Left=1, right=2, middle=4."""
    with guard:
        connected().mouse(dx, dy, buttons, wheel, duration_ms)
        return "Report queued"


@mcp.tool()
def box2_release() -> str:
    """Release all keys and buttons without ending the current session."""
    with guard:
        if active is None:
            return "No active session"
        active.send("RELEASE")
        return "Release requested"


@mcp.tool()
def box2_stop() -> str:
    """Release inputs and close the current connection."""
    global active
    with guard:
        if active:
            device, active = active, None
            device.close()
        return "Stopped"


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    add_transport_options(parser)
    target = vars(parser.parse_args())
    atexit.register(box2_stop)
    mcp.run(transport="stdio")
