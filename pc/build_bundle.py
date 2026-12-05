"""
组装 Windows 部署包（切片 E）。

只用标准库，可在 Linux/Windows 上运行：
  - 解压 Python embeddable 发行版；
  - 把 pyserial wheel 解压进 Lib/site-packages（无需联网、无需 pip）；
  - 打开 embeddable Python 的 site-packages 路径；
  - 复制对时脚本；
  - 放入 NSSM 和服务安装脚本；
  - 生成可直接拷到 Windows 的 zip。

python.org 的 embeddable 包不含 pip，而且 `._pth` 默认禁用 site，
所以这里不能 `pip install`，只能直接解压 wheel。pyserial 是纯 Python 包，
这样最稳。
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
import zipfile
from pathlib import Path

PC_DIR = Path(__file__).resolve().parent
REPO_DIR = PC_DIR.parent
VENDOR_DIR = PC_DIR / "vendor"
SERVICE_DIR = PC_DIR / "service"
DIST_DIR = REPO_DIR / "dist"

# 3.13+ 在 Windows 上把 time.time() 从 GetSystemTimeAsFileTime 换成
# GetSystemTimePreciseAsFileTime，分辨率从 ~15.6ms 提升到亚微秒。
# 本项目的 Offset 直接用 time.time()，所以必须用 3.13 或更新版本。
DEFAULT_PYTHON_ZIP = VENDOR_DIR / "python-3.13.12-embed-amd64.zip"
DEFAULT_PYSERIAL_WHEEL = VENDOR_DIR / "pyserial-3.5-py2.py3-none-any.whl"
DEFAULT_NSSM_ZIP = VENDOR_DIR / "nssm-2.24.zip"

# 只复制运行所需模块；测试文件不进部署包。
APP_FILES = [
    "gps_timesync.py",
    "time_protocol.py",
    "serial_link.py",
    "windows_clock.py",
    "ntp_server.py",
]

SERVICE_FILES = [
    "README.txt",
    "install_service.ps1",
    "uninstall_service.ps1",
    "run_timesync.cmd",
]

BUNDLE_NAME = "GpsTimeSync"
ZIP_NAME = "GpsTimeSync-windows-x64.zip"


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def extract_zip(zip_path: Path, dest: Path) -> None:
    with zipfile.ZipFile(zip_path) as zf:
        zf.extractall(dest)


def install_pyserial(wheel: Path, site_packages: Path) -> None:
    """wheel 本质是 zip；纯 Python 包直接解压即可，不需要 pip。"""
    site_packages.mkdir(parents=True, exist_ok=True)
    extract_zip(wheel, site_packages)
    if not (site_packages / "serial" / "__init__.py").is_file():
        raise SystemExit(f"pyserial wheel 解压后缺少 serial/：{wheel}")


def enable_site_packages(python_dir: Path) -> Path:
    """
    修改 embeddable Python 的 `python3xx._pth`。

    默认内容只有 python3xx.zip 和 .，且 `import site` 被注释掉，
    所以 `Lib/site-packages` 里的 pyserial 不会被导入。
    """
    pth_files = sorted(python_dir.glob("python*._pth"))
    if len(pth_files) != 1:
        raise SystemExit(f"预期一个 python*._pth，实际 {len(pth_files)} 个：{pth_files}")

    pth = pth_files[0]
    lines = pth.read_text(encoding="utf-8").splitlines()
    cleaned = [
        ln for ln in lines
        if ln.strip() not in ("Lib\\site-packages", "import site", "#import site")
        and not ln.strip().startswith("# Uncomment to run site.main()")
    ]
    cleaned.append(r"Lib\site-packages")
    # ._pth 的路径相对于 python.exe 所在目录。加上 ..\app，
    # 这样即使脚本没有自己插入 sys.path，同目录模块也能导入。
    cleaned.append(r"..\app")
    cleaned.append("import site")
    pth.write_text("\r\n".join(cleaned) + "\r\n", encoding="utf-8")
    return pth


def copy_app(app_dir: Path) -> None:
    app_dir.mkdir(parents=True, exist_ok=True)
    for name in APP_FILES:
        src = PC_DIR / name
        if not src.is_file():
            raise SystemExit(f"缺少脚本：{src}")
        shutil.copy2(src, app_dir / name)


def copy_service(bundle_dir: Path) -> None:
    if not SERVICE_DIR.is_dir():
        raise SystemExit(f"缺少服务脚本目录：{SERVICE_DIR}")
    for name in SERVICE_FILES:
        src = SERVICE_DIR / name
        if not src.is_file():
            raise SystemExit(f"缺少服务脚本：{src}")
        # .cmd/.ps1 统一成 CRLF，避免某些 Windows 环境下 LF-only 批处理解析异常。
        data = src.read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n")
        (bundle_dir / name).write_bytes(data)


def extract_nssm(nssm_zip: Path, dest: Path) -> None:
    """只取 win64/nssm.exe，不把源码和 32 位版本带进部署包。"""
    dest.mkdir(parents=True, exist_ok=True)
    member = "nssm-2.24/win64/nssm.exe"
    with zipfile.ZipFile(nssm_zip) as zf:
        try:
            info = zf.getinfo(member)
        except KeyError as exc:
            raise SystemExit(f"NSSM 压缩包内找不到 {member}") from exc
        (dest / "nssm.exe").write_bytes(zf.read(info))


def write_version_file(bundle_dir: Path, sources: dict[str, Path]) -> None:
    lines = [
        "GpsTimeSync Windows bundle",
        "",
        "Sources (sha256):",
    ]
    for label, path in sources.items():
        lines.append(f"  {label}: {path.name}")
        lines.append(f"    sha256 {sha256(path)}")
    (bundle_dir / "VERSION.txt").write_text("\n".join(lines) + "\n", encoding="utf-8")


def check_bundle(bundle_dir: Path) -> None:
    required = [
        bundle_dir / "python" / "python.exe",
        bundle_dir / "python" / "Lib" / "site-packages" / "serial" / "__init__.py",
        bundle_dir / "app" / "gps_timesync.py",
        bundle_dir / "nssm" / "nssm.exe",
        bundle_dir / "README.txt",
        bundle_dir / "install_service.ps1",
        bundle_dir / "uninstall_service.ps1",
        bundle_dir / "run_timesync.cmd",
        bundle_dir / "VERSION.txt",
    ]
    missing = [str(p) for p in required if not p.exists()]
    if missing:
        raise SystemExit("部署包自检失败，缺少：\n  " + "\n  ".join(missing))

    pth_files = sorted((bundle_dir / "python").glob("python*._pth"))
    if len(pth_files) != 1:
        raise SystemExit(f"部署包内预期一个 python*._pth，实际 {len(pth_files)} 个")
    pth = pth_files[0]
    text = pth.read_text(encoding="utf-8")
    if (r"Lib\site-packages" not in text
            or r"..\app" not in text
            or "import site" not in text):
        raise SystemExit(f"{pth.name} 未正确配置 site-packages/app 路径：\n{text}")


def make_zip(bundle_dir: Path, zip_path: Path) -> None:
    zip_path.parent.mkdir(parents=True, exist_ok=True)
    if zip_path.exists():
        zip_path.unlink()
    # 在 dist/ 下打包，zip 内顶层目录为 GpsTimeSync/。
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for path in sorted(bundle_dir.rglob("*")):
            if path.is_file():
                zf.write(path, path.relative_to(bundle_dir.parent))


def build(args: argparse.Namespace) -> int:
    python_zip = Path(args.python_zip)
    pyserial_wheel = Path(args.pyserial_wheel)
    nssm_zip = Path(args.nssm_zip)

    for p in (python_zip, pyserial_wheel, nssm_zip):
        if not p.is_file():
            raise SystemExit(f"找不到打包输入：{p}")

    out_root = Path(args.out)
    bundle_dir = out_root / BUNDLE_NAME
    if bundle_dir.exists():
        shutil.rmtree(bundle_dir)
    (bundle_dir / "python").mkdir(parents=True)
    (bundle_dir / "logs").mkdir()

    print(f"[1/6] 解压 Python embeddable：{python_zip.name}")
    extract_zip(python_zip, bundle_dir / "python")

    print(f"[2/6] 安装 pyserial：{pyserial_wheel.name}")
    install_pyserial(pyserial_wheel, bundle_dir / "python" / "Lib" / "site-packages")
    pth = enable_site_packages(bundle_dir / "python")
    print(f"      已启用 {pth.name} 的 Lib\\site-packages")

    print("[3/6] 复制对时脚本")
    copy_app(bundle_dir / "app")

    print("[4/6] 放入 NSSM 和 Windows 服务脚本")
    extract_nssm(nssm_zip, bundle_dir / "nssm")
    copy_service(bundle_dir)

    print("[5/6] 写 VERSION.txt 并自检")
    write_version_file(bundle_dir, {
        "python": python_zip,
        "pyserial": pyserial_wheel,
        "nssm": nssm_zip,
    })
    check_bundle(bundle_dir)

    zip_path = out_root / ZIP_NAME
    if args.no_zip:
        print(f"[6/6] 跳过 zip；部署目录：{bundle_dir}")
    else:
        print(f"[6/6] 打包：{zip_path}")
        make_zip(bundle_dir, zip_path)

    print()
    print("完成。把下面这个 zip 拷到 Windows x64，解压后以管理员身份运行 install_service.ps1：")
    print(f"  {zip_path}")
    print()
    print("先在 Windows 上做一次前台验证（会真正调时，需管理员）：")
    print(r"  .\run_timesync.cmd --once --verbose")
    return 0


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="组装 GpsTimeSync Windows 部署包")
    p.add_argument("--out", default=str(DIST_DIR), help=f"输出目录，默认 {DIST_DIR}")
    p.add_argument("--python-zip", default=str(DEFAULT_PYTHON_ZIP))
    p.add_argument("--pyserial-wheel", default=str(DEFAULT_PYSERIAL_WHEEL))
    p.add_argument("--nssm-zip", default=str(DEFAULT_NSSM_ZIP))
    p.add_argument("--no-zip", action="store_true", help="只生成目录，不生成 zip")
    return p


def main(argv: list[str] | None = None) -> int:
    return build(build_parser().parse_args(argv))


if __name__ == "__main__":
    sys.exit(main())
