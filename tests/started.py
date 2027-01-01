"""Macs look at every program before its first start: a quarter of a second each, one after the other."""
import hashlib, os, shutil, sys, tempfile


def known(exe):
    """What to start for exe, a program that was just built. On a Mac that is the file with the same bytes that was
    started in an earlier run of the tests, if there is one. The system empties the folder after some days."""
    if sys.platform != "darwin":
        return exe
    folder = os.path.join(tempfile.gettempdir(), "huz-started")
    os.makedirs(folder, exist_ok=True)
    with open(exe, "rb") as f:
        old = os.path.join(folder, hashlib.sha256(f.read()).hexdigest())
    if not os.path.exists(old):
        try:
            os.link(exe, old)
        except FileExistsError:  # another test was faster
            pass
        except OSError:  # a folder on another disk
            shutil.copy(exe, old + f".{os.getpid()}")
            os.replace(old + f".{os.getpid()}", old)
    return old
