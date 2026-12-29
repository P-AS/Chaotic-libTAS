#!/usr/bin/env python3
"""Integration smoke test against an already-running patched libTAS."""
import argparse
import json
import socket


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("socket")
    parser.add_argument("--savestates", action="store_true",
                        help="also overwrite and reload slot 10")
    args = parser.parse_args()
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(30)
        sock.connect(args.socket)
        with sock.makefile("rb") as stream:
            def receive():
                line = stream.readline()
                if not line:
                    raise EOFError("libTAS disconnected")
                return json.loads(line)

            def rpc(cmd, ok=True, **kwargs):
                sock.sendall((json.dumps({"cmd": cmd, "id": cmd, **kwargs}) + "\n").encode())
                reply = receive()
                assert reply["id"] == cmd, reply
                assert reply["ok"] is ok, reply
                return reply

            # Fragmented request and two coalesced requests exercise stream framing.
            sock.sendall(b'{"cmd":"pau')
            sock.sendall(b'se","id":"pause"}\n{"cmd":"status","id":"status"}\n')
            assert receive()["id"] == "pause"
            initial = receive()
            assert initial["id"] == "status" and not initial["running"], initial
            sock.sendall(b"not-json\n")
            assert receive()["ok"] is False
            rpc("save_state", ok=False, slot=11)
            rpc("step", ok=False, frames=0)
            rpc("set_inputs", ok=False, inputs={"keys": ["not_a_real_keysym"]})
            rpc("set_inputs", inputs={"keys": []})
            frame = int(initial["frame"])
            stepped = rpc("step", frames=1)
            assert int(stepped["frame"]) == frame + 1 and not stepped["running"], stepped
            assert rpc("get_inputs", frame=frame)["inputs"]["keys"] == []
            stepped = rpc("step", frames=3, inputs={"keys": []})
            assert int(stepped["frame"]) == frame + 4 and not stepped["running"], stepped
            rpc("hold_inputs", inputs={"keys": []})
            rpc("release_inputs")
            rpc("replace_frames", ok=False, start=frame, inputs=[{}])

            if args.savestates:
                saved = rpc("save_state", slot=10)
                rpc("step", frames=1, inputs={"keys": []})
                loaded = rpc("load_state", slot=10)
                assert loaded["frame"] == saved["frame"], loaded
            print("Remote control smoke test passed")


if __name__ == "__main__":
    main()
