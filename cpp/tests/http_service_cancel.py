"""Cancel a service with an accepted idle connection on each backend."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def check_backend(executable, scheduler, io):
    with socket.socket() as reserved:
        reserved.bind(("127.0.0.1", 0))
        port = reserved.getsockname()[1]
    source = f'''fn run_server(net: Net) -> Int
  intent "Keep serving until the owning task is cancelled."
  let result = http_serve(net, "127.0.0.1", {port}, 0, |request: HttpRequest| → HttpReply.HttpReply(200, [], text_bytes("ok")))
  otherwise → 0
fn main(net: Net, clock: Clock, out: Console) -> Unit
  intent "Cancel the whole service task with a bounded wait."
  let server = spawn run_server(net)
  let result = join_until(server, clock, now_millis(clock) + 1500)
  otherwise → println(out, "finished")
'''
    with tempfile.TemporaryDirectory(prefix="thesis-http-cancel-") as directory:
        path = Path(directory) / "server.ths"
        path.write_text(source, encoding="utf-8")
        env = os.environ.copy()
        env.update(THESIS_SCHED=scheduler, THESIS_IO=io, THESIS_WORKERS="1")
        started = time.monotonic()
        process = subprocess.Popen([executable, "run", str(path)], stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, env=env,
                                   creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        connection = None
        try:
            while time.monotonic() - started < 2:
                try:
                    connection = socket.create_connection(("127.0.0.1", port), timeout=0.1)
                    break
                except OSError:
                    if process.poll() is not None:
                        break
                    time.sleep(0.01)
            assert connection is not None, f"{scheduler}/{io}: listener did not start"
            # Keep this accepted socket open without sending request bytes.
            stdout, stderr = process.communicate(timeout=4)
            assert process.returncode == 0, (stdout, stderr)
            assert stdout.strip().splitlines()[-1] == b"finished", (stdout, stderr)
            assert time.monotonic() - started < 4, "idle recv delayed cancellation"
        finally:
            if connection:
                connection.close()
            if process.poll() is None:
                process.kill()
            process.communicate(timeout=5)


if __name__ == "__main__":
    executable = str(Path(sys.argv[1]).resolve())
    modes = [("mn", "poll"), ("thread", "poll"), ("mn", "block"), ("thread", "block")]
    if os.name == "nt":
        modes.insert(0, ("mn", "iocp"))
        modes.insert(1, ("thread", "iocp"))
    for scheduler, io in modes:
        check_backend(executable, scheduler, io)
    print("structured HTTP cancellation: accepted idle connections terminate on all backends")
