import subprocess as sp
import sys
import tempfile

with tempfile.TemporaryDirectory() as folder:
    with sp.Popen([sys.argv[1], folder], stdin=sp.PIPE, stdout=sp.PIPE, text=True) as server:
        instance = server.stdout.readline().strip()
        try:
            if len(instance) != 32:
                raise RuntimeError("startup failed")
            commands = [f"attach {instance}", "infra memory show summary",
                        "infra memory show modules", "infra memory show pool", "detach", "quit"]
            result = sp.run([sys.argv[2], "--dir", folder], input="\n".join(commands)+"\n",
                            text=True, capture_output=True, timeout=8, check=True)
            print(result.stdout)
            for fragment in ("current=4096", "diagnostic_bytes=512",
                             "live=4064 external=32", "cap=4096", "tracked=32 duplicate=1",
                             "charged=16777216 registered=16777216", "small_live=1 large_live=0"):
                if fragment not in result.stdout:
                    raise RuntimeError(fragment)
        finally:
            server.communicate("quit\n", timeout=5)
        if server.returncode:
            raise RuntimeError("teardown failed")
