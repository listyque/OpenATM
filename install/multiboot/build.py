import json,subprocess,os
from pathlib import Path
def launcher_include(out: Path, board: dict) -> str:
    profile = board['launcher']
    targets = profile['targets']
    if not targets or len({row[2] for row in targets}) != len(targets):
        raise ValueError('Launcher targets must be nonempty and have distinct exit codes')
    entries = []
    for title, detail, code, description in targets:
        if not (title and detail and description and isinstance(code, int) and 0 <= code <= 255):
            raise ValueError('Invalid launcher target')
        entries.append(f'    {{{json.dumps(title)}, {json.dumps(detail)}, {code}, {json.dumps(description)}}},')
    inc = out / 'include'
    inc.mkdir(parents=True, exist_ok=True)
    curve = board.get('battery_ocv_percent_mv', [])
    for i, (percent, mv) in enumerate(curve):
        if not (0 <= percent <= 100 and mv > 0) or (i and (percent <= curve[i-1][0] or mv <= curve[i-1][1])):
            raise ValueError('Battery curve must increase in both voltage and percentage')
    points = ', '.join(f'{{{pct},{mv}}}' for pct, mv in curve) or '{0,0}'
    gpu_rates = ', '.join(str(int(rate)) for rate in board['gpu_clock_mhz'])
    cpu_defaults = board['cpu_defaults']
    (inc / 'launcher-board.h').write_text(
        f'static const char device_name[] = {json.dumps(profile["device"])};\n'
        f'static const char board_soc[] = {json.dumps(board["soc"])};\n'
        f'static const int board_ram_mb = {int(board["ram_mb"])};\n'
        f'static const int gpu_rates[] = {{0, {gpu_rates}}};\n'
        f'enum {{ gpu_required_ddr_mhz = {int(board.get("gpu_required_ddr_mhz", 0))} }};\n'
        f'static const int default_cpu_mhz = {int(cpu_defaults["mhz"])};\n'
        f'static const char default_cpu_governor[] = {json.dumps(cpu_defaults["governor"])};\n'
        f'enum {{ ddr_test_max_mhz = {int(board.get("ddr_test_max_mhz", 0))} }};\n'
        f'static const int ocv_points[][2] = {{{points}}};\n'
        f'static const int ocv_count = {len(curve)};\n'
        'static const struct boot_target targets[] = {\n' + '\n'.join(entries) + '\n};\n')
    return '-I' + str(inc)


def build():
    import sys
    os.chdir(Path(__file__).resolve().parent)
    zig = ["zig"]
    if os.name == "nt":
        zig = ["wsl.exe"]
        if os.getenv("OPENATM_WSL"):
            zig.extend(["-d", os.environ["OPENATM_WSL"]])
        zig += ["--", "sh", "./zig.sh"]
    for name in ("project-x", "xgb35"):
        board = json.loads(Path(name+".json").read_bytes())
        out = Path("out") / name
        flags = [launcher_include(out, board).replace(chr(92), "/")]
        if board["display"].get("panel") == "jd9161c":
            flags.append("-DOPENATM_LCD_ROTATE_CCW")
        subprocess.run(zig + ["cc", "-target", "arm-linux.3.10-musleabihf",
            "-mcpu=cortex_a5+neon+vfp4", "-std=gnu11", "-Os", "-s", "-static",
            "-Iinclude", *flags, "userspace/openatmshell.c", "-lm",
            "-o", (out/"openatmshell").as_posix()], check=True)

def package():
    import hashlib
    from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

    dest = Path("../downloads")
    dest.mkdir(exist_ok=True)
    sd = {p.relative_to("sd").as_posix():p for p in [
        Path("sd/openatm/config/palettes.tsv"),
        Path("sd/openatm/languages/ru/multiboot.tsv"),
        Path("sd/openatm/languages/en/multiboot.tsv")]}
    if len(sd["openatm/config/palettes.tsv"].read_text(encoding="utf-8").splitlines()) != 12:
        raise ValueError("Check palette count")
    items = {"OpenATM-Languages-Palettes": sd}
    source = [Path(f) for f in ("COPYING", "build.py", "zig.sh", "Build-Multiboot.cmd",
              "project-x.json", "xgb35.json", "README.md")]
    for folder in ("include", "userspace", "sd"):
        source += sorted(p for p in Path(folder).rglob("*") if p.is_file() and
                         p.suffix in (".h", ".c", ".tsv"))
    for name in ("project-x", "xgb35"):
        binary = Path("out") / name / "openatmshell"
        header = binary.read_bytes()[:40]
        if header[:6] != b"\x7fELF\x01\x01" or header[18:20] != b"\x28\x00":
            raise ValueError(name)
        items["Multiboot-" + name] = {
            "integration/" + name + "/openatmshell": binary,
            **{"source/multiboot/"+p.as_posix():p for p in source}}
    checks = []
    for name, entries in items.items():
        path = dest / (name+".zip")
        with ZipFile(path, "w") as archive:
            for member, file in sorted(entries.items()):
                info = ZipInfo(member)
                info.create_system = 3
                info.external_attr = (0o100755 if file.name == "openatmshell" else 0o100644) << 16
                archive.writestr(info, file.read_bytes(), compress_type=ZIP_DEFLATED)
        with ZipFile(path) as archive:
            if archive.testzip() or any(archive.read(k) != v.read_bytes() for k,v in entries.items()):
                raise ValueError(name)
        checks.append(hashlib.sha256(path.read_bytes()).hexdigest()+"  "+path.name)
    (dest/"SHA256SUMS").write_bytes(("\n".join(checks)+"\n").encode())
    print(*checks, sep="\n")


if __name__ == "__main__":
    build()
    package()
