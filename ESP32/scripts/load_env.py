import os
import re
from SCons.Script import COMMAND_LINE_TARGETS

Import("env")

project_dir = env.subst("$PROJECT_DIR")
candidates = [
    os.path.join(project_dir, ".env"),
    os.path.join(os.path.dirname(project_dir), ".env"),
]

values = {}
env_path = next((p for p in candidates if os.path.isfile(p)), None)
if env_path:
    print(f"[ENV] Loading variables from {env_path}")
    defines = []
    with open(env_path, "r", encoding="utf-8") as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, val = line.split("=", 1)
            key = key.strip()
            val = val.strip()
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
                val = val[1:-1]
            if key:
                values[key] = val
                # Escape '$' เพื่อป้องกัน SCons แปลความหมายตัวอักษรในรหัสผ่านผิดพลาด
                safe_val = val.replace("$", "$$")
                defines.append((key, env.StringifyMacro(safe_val)))
    if defines:
        env.Append(CPPDEFINES=defines)
else:
    print("[ENV] Warning: .env not found, using fallback values")
# Only the OTA environment uses the network uploader. USB builds stay unchanged.
if env.get("PIOENV") == "node2_s3_ota":
    is_upload = "upload" in COMMAND_LINE_TARGETS
    host = values.get("OTA_HOST", "")
    password = values.get("OTA_PASSWORD", "")

    # Preserve explicit --upload-port or platformio.ini settings, if supplied.
    if not env.subst("$UPLOAD_PORT"):
        if host and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]*", host):
            env.Replace(UPLOAD_PORT=host)
        elif is_upload:
            raise RuntimeError("[OTA] Set OTA_HOST in .env to the Node 2 IP or hostname.")

    # PlatformIO Core prepends UPLOAD_FLAGS to UPLOADERFLAGS after its builder.
    # Do not expose the password in our own logs.
    flags = list(env.get("UPLOAD_FLAGS", []))
    has_auth = any(
        flag == "--auth" or flag.startswith("--auth=")
        or flag == "-a" or (flag.startswith("-a") and not flag.startswith("--"))
        for flag in flags
    )
    has_port = any(
        flag == "--port" or flag.startswith("--port=")
        or flag == "-p" or (flag.startswith("-p") and not flag.startswith("--"))
        for flag in flags
    )

    if not has_port:
        flags.append("--port=3232")

    if not has_auth:
        # Restrict automatically forwarded passwords to shell-safe characters
        # (Windows/SCons quoting otherwise varies by version).
        valid_password = (
            len(password) >= 12
            and password not in ("YOUR_PRIVATE_OTA_PASSWORD", "YOUR_OTA_PASSWORD")
            and re.fullmatch(r"[A-Za-z0-9_.-]+", password)
        )
        if valid_password:
            flags.append("--auth=" + password)
        elif is_upload:
            raise RuntimeError(
                "[OTA] Set a real OTA_PASSWORD (12+ characters: letters, "
                "digits, underscore, dot or hyphen) in .env, matching Node 2."
            )

    env.Replace(UPLOAD_FLAGS=flags)
    if is_upload:
        print("[OTA] Target configured; authentication flags set (password hidden here).")
