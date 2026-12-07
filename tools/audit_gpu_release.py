#!/usr/bin/env python3
import json
import os
import pathlib
import py_compile
import re
import subprocess
import sys
import tempfile


REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent

BINARY_MAGICS = (
    b"\xfe\xed\xfa\xce",
    b"\xce\xfa\xed\xfe",
    b"\xfe\xed\xfa\xcf",
    b"\xcf\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
    b"\x7fELF",
    b"PK\x03\x04",
    b"\x1f\x8b",
)

FORBIDDEN_SUFFIXES = (
    ".bin",
    ".o",
    ".dylib",
    ".so",
    ".a",
    ".zip",
    ".tar.gz",
    ".tgz",
    ".tar",
    ".xz",
)

REQUIRED_LICENSE_FILES = (
    "LICENSE",
    "THIRD_PARTY_NOTICES.md",
    "kernel/PhxAccel/LICENSE.PolyForm-NC",
    "userspace/NVMTLDriver/LICENSE",
    "licenses/PolyForm-Noncommercial-1.0.0.txt",
    "licenses/MIT.txt",
    "licenses/GPL-2.0-only.txt",
    "licenses/LGPL-2.1-or-later.txt",
    "licenses/LGPL-3.0-or-later.txt",
    "licenses/GPL-3.0.txt",
    "licenses/Apache-2.0.txt",
    "licenses/LICENSE.amdgpu.txt",
    "licenses/LLVM-LICENSE.txt",
    "licenses/ZSTD-LICENSE.txt",
)

NULLMOTH_NOTICE_TARGETS = (
    "LICENSE",
    "THIRD_PARTY_NOTICES.md",
    "kernel/PhxAccel/LICENSE.PolyForm-NC",
    "userspace/NVMTLDriver/LICENSE",
)

NULLMOTH_REQUIRED_NOTICE = (
    "Required Notice: Copyright (c) 2026 NullMoth Systems "
    "(https://nullmothsystems.com)"
)


def iter_repo_files(repo_root):
    collected = []
    for current_root, dir_names, file_names in os.walk(repo_root):
        dir_names[:] = sorted(
            dir_item for dir_item in dir_names if dir_item not in (".git", "__pycache__")
        )
        for file_name in sorted(file_names):
            collected.append(pathlib.Path(current_root) / file_name)
    return collected


def run_command_stdout(cmd_args):
    try:
        proc = subprocess.run(
            cmd_args,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        return proc.returncode, proc.stdout, proc.stderr
    except OSError as exc:
        return 127, "", str(exc)


def decode_ioreg_data_value(raw_value):
    cleaned = raw_value.strip()
    if cleaned.startswith('"') and cleaned.endswith('"'):
        return cleaned[1:-1]
    if cleaned.startswith("<") and cleaned.endswith(">"):
        hex_str = re.sub(r"[^0-9a-fA-F]", "", cleaned)
        if len(hex_str) >= 2 and len(hex_str) % 2 == 0:
            try:
                decoded = bytes.fromhex(hex_str).rstrip(b"\x00").decode("ascii", errors="ignore")
                return decoded.strip()
            except ValueError:
                return ""
    return cleaned


def read_host_hardware_secrets():
    secrets = {}
    ret_expert, expert_out, _err_expert = run_command_stdout(
        ["/usr/sbin/ioreg", "-rd1", "-c", "IOPlatformExpertDevice"]
    )
    if ret_expert == 0:
        for field_name in ("IOPlatformSerialNumber", "IOPlatformUUID"):
            pattern = re.compile(rf'"{field_name}"\s*=\s*([^\n]+)')
            matched = pattern.search(expert_out)
            if matched:
                field_val = decode_ioreg_data_value(matched.group(1))
                if len(field_val) >= 8:
                    secrets[field_name] = field_val
    ret_opts, opts_out, _err_opts = run_command_stdout(
        ["/usr/sbin/ioreg", "-p", "IODeviceTree", "-n", "options", "-r"]
    )
    if ret_opts == 0:
        mlb_match = re.search(r'"[^"]*:MLB"\s*=\s*([^\n]+)', opts_out)
        if not mlb_match:
            mlb_match = re.search(r'"MLB"\s*=\s*([^\n]+)', opts_out)
        if mlb_match:
            mlb_val = decode_ioreg_data_value(mlb_match.group(1))
            if len(mlb_val) >= 8:
                secrets["MLB"] = mlb_val
    if "MLB" not in secrets:
        ret_nv, nv_out, _err_nv = run_command_stdout(
            ["/usr/sbin/nvram", "4D1EDE05-38C7-4A6A-9CC6-4BCCA8B38C14:MLB"]
        )
        if ret_nv == 0 and "\t" in nv_out:
            mlb_nv = nv_out.split("\t", 1)[1].strip()
            if len(mlb_nv) >= 8:
                secrets["MLB"] = mlb_nv
    return secrets


def build_forbidden_keywords():
    user_name = os.environ.get("USER", "")
    patterns = [
        ("HOME_PATH", "".join(("/", "Users", "/", "macos"))),
        ("WORKSPACE_DIR", "".join(("Work", "Buddy"))),
        ("APFS_VOL_PREFIX", "".join(("CAF8", "29A2"))),
        ("SENSITIVE_DIGITS", "".join(("777", "777"))),
        ("LAN_SUBNET", "".join(("192.", "168.", "12."))),
    ]
    if user_name and user_name not in ("root", "Shared"):
        user_home_frag = "".join(("/", "Users", "/", user_name))
        if all(pair[1] != user_home_frag for pair in patterns):
            patterns.append(("ACTIVE_USER_HOME", user_home_frag))
    return tuple(patterns)


def check_privacy(repo_root, repo_files):
    host_secrets = read_host_hardware_secrets()
    keyword_pairs = build_forbidden_keywords()
    findings = []
    for file_path in repo_files:
        rel_path = file_path.relative_to(repo_root).as_posix()
        raw_bytes = file_path.read_bytes()
        text_lower = raw_bytes.decode("utf-8", errors="ignore").lower()
        for secret_label, secret_value in host_secrets.items():
            if secret_value.lower() in text_lower:
                findings.append(f"{rel_path}: matched live host {secret_label}")
        for keyword_label, keyword_value in keyword_pairs:
            if keyword_value.lower() in text_lower:
                findings.append(f"{rel_path}: matched forbidden pattern [{keyword_label}]")
    detail_msg = (
        f"scanned {len(repo_files)} files; live host keys={sorted(host_secrets.keys())}; "
        f"hits={len(findings)}"
    )
    return len(findings) == 0, detail_msg, findings


def check_forbidden_binaries(repo_root, repo_files):
    findings = []
    for file_path in repo_files:
        rel_path = file_path.relative_to(repo_root).as_posix()
        lower_name = file_path.name.lower()
        lower_rel = rel_path.lower()
        if ".kext/" in lower_rel or lower_name.endswith(".kext"):
            findings.append(f"{rel_path}: forbidden .kext bundle artifact in source repo")
        for suffix_item in FORBIDDEN_SUFFIXES:
            if lower_name.endswith(suffix_item):
                findings.append(f"{rel_path}: forbidden binary/archive extension {suffix_item}")
        raw_bytes = file_path.read_bytes()
        header_bytes = raw_bytes[:4]
        if any(header_bytes.startswith(magic_sig) for magic_sig in BINARY_MAGICS):
            findings.append(f"{rel_path}: forbidden Mach-O/ELF/archive binary")
            continue
        if b"\x00" in raw_bytes:
            findings.append(f"{rel_path}: unexpected binary content containing NUL bytes")
    detail_msg = f"verified {len(repo_files)} source files; forbidden binaries={len(findings)}"
    return len(findings) == 0, detail_msg, findings


def check_syntax(repo_root, repo_files):
    findings = []
    plist_count = 0
    shell_count = 0
    python_count = 0
    json_count = 0
    with tempfile.TemporaryDirectory() as temp_dir:
        for idx, file_path in enumerate(repo_files):
            rel_path = file_path.relative_to(repo_root).as_posix()
            suffix = file_path.suffix.lower()
            if suffix == ".plist":
                plist_count += 1
                ret_code, _out_txt, err_msg = run_command_stdout(
                    ["/usr/bin/plutil", "-lint", str(file_path)]
                )
                if ret_code != 0:
                    findings.append(f"{rel_path}: plutil failed: {err_msg.strip()}")
            elif suffix == ".sh":
                shell_count += 1
                ret_code, _out_txt, err_msg = run_command_stdout(
                    ["/bin/bash", "-n", str(file_path)]
                )
                if ret_code != 0:
                    findings.append(f"{rel_path}: bash -n failed: {err_msg.strip()}")
            elif suffix == ".py":
                python_count += 1
                pyc_target = os.path.join(temp_dir, f"mod_{idx}.pyc")
                try:
                    py_compile.compile(str(file_path), cfile=pyc_target, doraise=True)
                except py_compile.PyCompileError as exc:
                    findings.append(f"{rel_path}: py_compile failed: {exc.msg}")
            elif suffix == ".json":
                json_count += 1
                try:
                    json.loads(file_path.read_text(encoding="utf-8"))
                except (OSError, ValueError) as exc:
                    findings.append(f"{rel_path}: json parse failed: {exc}")
    detail_msg = (
        f"py={python_count}, sh={shell_count}, plist={plist_count}, json={json_count}; "
        f"errors={len(findings)}"
    )
    return len(findings) == 0, detail_msg, findings


def check_abi_consistency(repo_root):
    findings = []
    abi_targets = (
        (
            "kernel/PhxBringup/PhxNativeABI.h",
            (
                (r"#define\s+PHX_HDMI_STATE_VER\s+2u?\b", "PHX_HDMI_STATE_VER == 2"),
                (r"#define\s+PHX_HDMI_STATE_VER_V1\s+1u?\b", "PHX_HDMI_STATE_VER_V1 == 1"),
                (r"uint8_t\s+edid\s*\[\s*512\s*\]\s*;", "uint8_t edid[512]"),
                (r"uint8_t\s+edid\s*\[\s*256\s*\]\s*;", "uint8_t edid[256]"),
                (r"sizeof\s*\(\s*struct\s+phx_hdmi_state\s*\)\s*==\s*576", "sizeof(phx_hdmi_state) == 576"),
                (r"sizeof\s*\(\s*struct\s+phx_hdmi_state_v1\s*\)\s*==\s*320", "sizeof(phx_hdmi_state_v1) == 320"),
            ),
        ),
        (
            "kernel/StrixAMDFB/include/PhxAMDFB_Layout.h",
            (
                (r"kPhxHdmiStateVerV1\s*=\s*1[Uu]?\s*;", "kPhxHdmiStateVerV1 == 1"),
                (r"kPhxHdmiStateVerV2\s*=\s*2[Uu]?\s*;", "kPhxHdmiStateVerV2 == 2"),
                (r"kPhxHdmiStateVer\s*=\s*kPhxHdmiStateVerV2\s*;", "kPhxHdmiStateVer == V2"),
                (r"uint8_t\s+edid\s*\[\s*512\s*\]\s*;", "uint8_t edid[512]"),
                (r"sizeof\s*\(\s*PhxHdmiState\s*\)\s*==\s*576", "sizeof(PhxHdmiState) == 576"),
            ),
        ),
        (
            "userspace/phxhdmi/phxhdmi_common.h",
            (
                (r"#define\s+PHX_HDMI_STATE_VER\s+2u?\b", "PHX_HDMI_STATE_VER == 2"),
                (r"#define\s+PHX_HDMI_STATE_VER_V1\s+1u?\b", "PHX_HDMI_STATE_VER_V1 == 1"),
                (r"uint8_t\s+edid\s*\[\s*512\s*\]\s*;", "uint8_t edid[512]"),
                (r"uint8_t\s+edid\s*\[\s*256\s*\]\s*;", "uint8_t edid[256]"),
                (r"sizeof\s*\(\s*struct\s+phx_hdmi_state\s*\)\s*==\s*576", "sizeof(phx_hdmi_state) == 576"),
                (r"sizeof\s*\(\s*struct\s+phx_hdmi_state_v1\s*\)\s*==\s*320", "sizeof(phx_hdmi_state_v1) == 320"),
            ),
        ),
    )
    for rel_path, checks in abi_targets:
        full_path = repo_root / rel_path
        if not full_path.is_file():
            findings.append(f"{rel_path}: missing ABI header")
            continue
        content = full_path.read_text(encoding="utf-8", errors="ignore")
        for regex_str, desc_text in checks:
            if not re.search(regex_str, content):
                findings.append(f"{rel_path}: missing expected ABI contract ({desc_text})")
    detail_msg = f"checked 3 HDMI ABI headers (v2=576B + v1=320B); mismatches={len(findings)}"
    return len(findings) == 0, detail_msg, findings


def check_licenses(repo_root):
    findings = []
    for rel_path in REQUIRED_LICENSE_FILES:
        full_path = repo_root / rel_path
        if not full_path.is_file() or full_path.stat().st_size == 0:
            findings.append(f"{rel_path}: missing or empty license/notice file")
    for rel_path in NULLMOTH_NOTICE_TARGETS:
        full_path = repo_root / rel_path
        if full_path.is_file():
            text = full_path.read_text(encoding="utf-8", errors="ignore")
            if NULLMOTH_REQUIRED_NOTICE not in text:
                findings.append(f"{rel_path}: missing NullMoth Systems Required Notice")
            if "PolyForm" not in text:
                findings.append(f"{rel_path}: missing PolyForm-NC 1.0.0 reference")
    detail_msg = (
        f"verified {len(REQUIRED_LICENSE_FILES)} license/notice files and "
        f"{len(NULLMOTH_NOTICE_TARGETS)} NullMoth PolyForm-NC notices; issues={len(findings)}"
    )
    return len(findings) == 0, detail_msg, findings


def check_docs_and_phxdebug(repo_root):
    findings = []
    doc_names = (
        "README.md",
        "README_CN.md",
        "docs/INSTALL.md",
        "docs/INSTALL_CN.md",
        "docs/PORTING.md",
        "docs/PORTING_CN.md",
        "LICENSE",
        "THIRD_PARTY_NOTICES.md",
    )
    phxdebug_docs = (
        "README.md",
        "README_CN.md",
        "docs/INSTALL.md",
        "docs/INSTALL_CN.md",
        "docs/PORTING.md",
        "docs/PORTING_CN.md",
    )
    known_prefixes = (
        "common/",
        "kernel/",
        "userspace/",
        "scripts/",
        "config/",
        "launchd/",
        "optional/",
        "licenses/",
        "tools/",
    )
    top_files = {
        "README.md",
        "README_CN.md",
        "docs/INSTALL.md",
        "docs/INSTALL_CN.md",
        "docs/PORTING.md",
        "docs/PORTING_CN.md",
        "LICENSE",
        "THIRD_PARTY_NOTICES.md",
        "build-all.sh",
        "install.sh",
        ".gitignore",
    }
    md_link_re = re.compile(r"\[[^\]]+\]\(([^)]+)\)")
    code_span_re = re.compile(r"`([^`\n]+)`")
    checked_links = 0
    for doc_name in doc_names:
        doc_path = repo_root / doc_name
        if not doc_path.is_file():
            findings.append(f"{doc_name}: missing document")
            continue
        content = doc_path.read_text(encoding="utf-8", errors="ignore")
        for match in md_link_re.finditer(content):
            raw_target = match.group(1).strip()
            if (
                raw_target.startswith("http://")
                or raw_target.startswith("https://")
                or raw_target.startswith("mailto:")
                or raw_target.startswith("#")
            ):
                continue
            clean_target = raw_target.split("#", 1)[0]
            if not clean_target:
                continue
            checked_links += 1
            resolved = (doc_path.parent / clean_target).resolve()
            if not resolved.exists():
                findings.append(f"{doc_name}: broken markdown link -> {clean_target}")
        for match in code_span_re.finditer(content):
            token = match.group(1).strip()
            if " " in token or "*" in token or "<" in token or ">" in token or ".." in token:
                continue
            if token in top_files or token.startswith(known_prefixes):
                checked_links += 1
                candidate = repo_root / token.rstrip("/")
                if not candidate.exists():
                    findings.append(f"{doc_name}: missing backticked path -> {token}")
        if doc_name in phxdebug_docs:
            if "phxdebug=1" not in content:
                findings.append(f"{doc_name}: missing mandatory phxdebug=1 reminder")
    detail_msg = (
        f"checked {checked_links} local doc links/paths and phxdebug=1 reminders "
        f"across {len(doc_names)} docs; issues={len(findings)}"
    )
    return len(findings) == 0, detail_msg, findings


def main():
    repo_files = iter_repo_files(REPO_ROOT)
    checks = (
        ("1/6 Privacy Scan", check_privacy(REPO_ROOT, repo_files)),
        ("2/6 Forbidden Binary Scan", check_forbidden_binaries(REPO_ROOT, repo_files)),
        ("3/6 Syntax Validation", check_syntax(REPO_ROOT, repo_files)),
        ("4/6 Cross-Module HDMI ABI Consistency", check_abi_consistency(REPO_ROOT)),
        ("5/6 License & Notice Completeness", check_licenses(REPO_ROOT)),
        ("6/6 Documentation Links & phxdebug=1 Check", check_docs_and_phxdebug(REPO_ROOT)),
    )
    passed_count = 0
    print(f"Audit root: {REPO_ROOT.name} (total files: {len(repo_files)})")
    for label_text, (is_pass, summary_text, issues) in checks:
        status_tag = "PASS" if is_pass else "FAIL"
        if is_pass:
            passed_count += 1
        print(f"[{status_tag}] {label_text}: {summary_text}")
        for issue_line in issues:
            print(f"  - {issue_line}")
    print(f"Summary: {passed_count}/{len(checks)} PASS")
    return 0 if passed_count == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
