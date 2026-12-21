"""Exercise Kiki's initrd against a late NVMe namespace without a change event."""

import json
import subprocess
import sys
import tempfile
import time
from compression import zstd
from pathlib import Path


def prepare(system, work):
    # QEMU direct boot needs the ARM64 Image inside Gravity's EFI zboot file.
    kernel = (system / "kernel").read_bytes()
    offset = int.from_bytes(kernel[8:12], "little")
    image = zstd.ZstdDecompressor().decompress(kernel[offset:])
    if image[56:60] != b"ARMd":
        raise ValueError("Expected an ARM64 kernel")
    (work / "Image").write_bytes(image)

    root = (system / "etc/fstab").read_text().split()
    uuid = Path(root[root.index("/") - 1]).name
    (work / "root/nixos/etc").mkdir(parents=True)
    (work / "root/nixos/etc/os-release").write_text("ID=nixos\n")
    with (work / "ssd").open("wb") as disk:
        disk.truncate(256 << 20)
    subprocess.run(
        [
            "mkfs.btrfs",
            "-q",
            "-s",
            "16k",
            "-U",
            uuid,
            "-r",
            "root",
            "-u",
            "rw:nixos",
            "ssd",
        ],
        cwd=work,
        check=True,
    )


def command(vm, action, **args):
    vm.stdin.write(json.dumps({"execute": action, "arguments": args}) + "\n")
    vm.stdin.flush()
    while True:
        result = json.loads(vm.stdout.readline())
        if "error" in result:
            raise RuntimeError(result)
        if "return" in result:
            return


def test(system, work):
    params = (system / "kernel-params").read_text().strip()
    args = [
        "qemu-system-aarch64",
        "-machine",
        "virt,gic-version=3",
        "-cpu",
        "max",
        "-accel",
        "tcg",
        "-smp",
        "3",
        "-m",
        "2048",
        "-nodefaults",
        "-nic",
        "none",
        "-display",
        "none",
        "-no-reboot",
        "-serial",
        "file:serial",
        "-qmp",
        "stdio",
        "-kernel",
        "Image",
        "-initrd",
        system / "initrd",
        "-append",
        f"init={system}/init {params} console=ttyAMA0 loglevel=7 systemd.show_status=yes",
        "-drive",
        "if=none,id=ssd,file=ssd,format=raw,snapshot=on",
        "-device",
        "nvme,id=ctrl,serial=Kiki,aer_max_queued=0",
    ]
    with subprocess.Popen(
        args, cwd=work, text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE
    ) as vm:
        try:
            command(vm, "qmp_capabilities")
            attached = False
            deadline = time.monotonic() + 180
            while vm.poll() is None and time.monotonic() < deadline:
                time.sleep(0.2)
                log = (work / "serial").read_text(errors="replace")
                if not attached and any(
                    "Starting " in line and "kiki-storage.service" in line
                    for line in log.splitlines()
                ):
                    command(
                        vm,
                        "device_add",
                        driver="nvme-ns",
                        drive="ssd",
                        bus="ctrl",
                        nsid=1,
                    )
                    attached = True
                if any(
                    "Mounted " in line and "/sysroot" in line
                    for line in log.splitlines()
                ):
                    if (
                        attached
                        and "Kiki: rescanning" in log
                        and "first mount of filesystem" in log
                    ):
                        print(
                            "PASS: discovered the late namespace and mounted /sysroot"
                        )
                        return
                    break
                if "emergency mode" in log:
                    break
            raise RuntimeError((work / "serial").read_text(errors="replace")[-3000:])
        finally:
            vm.kill()


if __name__ == "__main__":
    system = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        prepare(system, Path(tmp))
        test(system, Path(tmp))
