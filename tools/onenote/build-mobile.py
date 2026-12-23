"""Build the Frondly ARMv4T OneNote provider client with LLVM 19."""
import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory


def build(source: Path, upstream: Path, output: Path) -> None:
    spec = importlib.util.spec_from_file_location("frond_ce", upstream)
    frond = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(frond)

    with TemporaryDirectory(prefix="mobile-", dir=output.parent) as directory:
        work = Path(directory)

        def run(*command: str) -> None:
            subprocess.run(command, cwd=work, check=True)

        run("clang-19", "--target=thumbv4t-none-eabi", "-mcpu=arm920t", "-mthumb",
            "-ffreestanding", "-fshort-wchar", "-fno-stack-protector", "-fno-unwind-tables",
            "-Oz", "-Wall", "-Wextra", "-Werror", "-S", str(source), "-o", "mobile-elf.s")
        assembly = frond.coff_assembly((work / "mobile-elf.s").read_text(), False)
        # Restore the section after an ELF common symbol becomes a COFF BSS definition.
        lines = []
        section = ".text"
        common = False
        for line in assembly.splitlines():
            if line == ".bss":
                common = True
            elif line.startswith((".section ", ".text", ".data")):
                section = line
            lines.append(line)
            if common and line.startswith(".zero "):
                lines.append(section)
                common = False
        (work / "mobile.s").write_text("\n".join(lines) + "\n")
        run("clang-19", "--target=armv7-pc-windows-msvc", "-c", "mobile.s", "-o", "mobile.obj")
        imports = (
            "LoadLibraryW", "GetProcAddressW", "CreateFileW", "ReadFile", "WriteFile",
            "CloseHandle", "GetLastError", "MoveFileW", "GetCommandLineW",
            "FindFirstFileW", "FindNextFileW", "FindClose", "DeleteFileW",
        )
        (work / "coredll.def").write_text("LIBRARY coredll.dll\nEXPORTS\n" + "\n".join(imports))
        run("llvm-dlltool-19", "-m", "arm", "-d", "coredll.def", "-l", "coredll.lib")
        run("lld-link-19", "/machine:arm", "/entry:autorun", "/subsystem:windows,4.0",
            "/nodefaultlib", "/timestamp:0", "/out:mobile.exe", "mobile.obj", "coredll.lib")

        image = bytearray((work / "mobile.exe").read_bytes())
        header, = struct.unpack_from("<I", image, 60)
        if image[header:header + 6] != b"PE\0\0\xc4\x01":
            raise ValueError("Expected an ARMNT PE image")
        struct.pack_into("<H", image, header + 4, 0x1C2)
        struct.pack_into("<HHI", image, header + 24 + 68, 9, 0, 65536)
        output.write_bytes(image)


if __name__ == "__main__":
    build(*(Path(argument).resolve() for argument in sys.argv[1:]))
