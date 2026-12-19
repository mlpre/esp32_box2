"""BOX2 stdio MCP server. No provisioning or privileged device settings."""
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
    """Read the device status. Does not request or approve keyboard/mouse output."""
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
    """Request a single local grant. Hold L on BOX2 for one second within 60 seconds."""
    global active
    with guard:
        box2_stop()
        device = Controller(**target)
        try:
            device.claim()
        except BaseException:
            device.close()
            raise
        active = device
        return "Local grant active. Call box2_stop when finished."


def granted():
    if not active:
        raise RuntimeError("Call box2_request and wait for physical approval")
    return active


@mcp.tool()
def box2_keys(usages: list[int], modifiers: int = 0, duration_ms: int = 80) -> str:
    """Send one bounded USB HID keyboard state, <=6 usages, modifier bit mask, 1..2000 ms."""
    with guard:
        granted().keys(usages, modifiers, duration_ms)
        return "Report queued"


@mcp.tool()
def box2_mouse(dx: int = 0, dy: int = 0, buttons: int = 0,
               wheel: int = 0, duration_ms: int = 80) -> str:
    """Send relative motion and complete button state. Left=1, right=2, middle=4."""
    with guard:
        granted().mouse(dx, dy, buttons, wheel, duration_ms)
        return "Report queued"


@mcp.tool()
def box2_release() -> str:
    """Release all keys and buttons without ending the current session."""
    with guard:
        granted().send("RELEASE")
        return "Release requested"


@mcp.tool()
def box2_stop() -> str:
    """Revoke the grant and close the transport."""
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
