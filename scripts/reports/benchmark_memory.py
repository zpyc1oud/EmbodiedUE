"""Sample the training process and its local UE worker independently of step timing."""

from __future__ import annotations

import contextlib
import json
import threading
import time
from collections.abc import Callable, Iterator
from contextlib import contextmanager
from pathlib import Path

import psutil
import torch


@contextmanager
def record_memory(directory: Path, progress: Path | None = None) -> Iterator[None]:
    directory.mkdir(parents=True, exist_ok=True)
    stop = threading.Event()
    trainer = psutil.Process()
    cuda_ready: Callable[[], bool] = torch.cuda.is_initialized
    start = time.perf_counter()

    def sample() -> None:
        worker = None
        with (directory / "memory.jsonl").open("x", encoding="utf8") as sink:
            while True:
                if worker is None:
                    for child in trainer.children():
                        with contextlib.suppress(psutil.NoSuchProcess):
                            if child.name().lower().startswith("unrealeditor"):
                                worker = child
                                break
                row: dict[str, object] = {
                    "elapsed_s": time.perf_counter() - start,
                    "active": progress is None or (progress.exists() and progress.stat().st_size > 0),
                }
                for name, proc in (("python", trainer), ("ue", worker)):
                    if proc is None:
                        continue
                    try:
                        info = proc.memory_info()
                        cpu = proc.cpu_times()
                    except psutil.NoSuchProcess:
                        continue
                    row[name + "_pid"] = proc.pid
                    row[name + "_rss"] = info.rss
                    row[name + "_private"] = getattr(info, "private", None)
                    row[name + "_cpu_s"] = cpu.user + cpu.system
                if cuda_ready():
                    row["cuda_allocated"] = torch.cuda.memory_allocated()
                    row["cuda_reserved"] = torch.cuda.memory_reserved()
                sink.write(json.dumps(row) + "\n")
                sink.flush()
                if stop.wait(0.2):
                    break

    thread = threading.Thread(target=sample, daemon=True)
    thread.start()
    try:
        yield
    finally:
        stop.set()
        thread.join()
