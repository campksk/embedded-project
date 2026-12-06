import os

Import("env")

project_dir = env.subst("$PROJECT_DIR")
candidates = [
    os.path.join(project_dir, ".env"),
    os.path.join(os.path.dirname(project_dir), ".env"),
]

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
                # Escape '$' เพื่อป้องกัน SCons แปลความหมายตัวอักษรในรหัสผ่านผิดพลาด
                safe_val = val.replace("$", "$$")
                defines.append((key, env.StringifyMacro(safe_val)))
    if defines:
        env.Append(CPPDEFINES=defines)
else:
    print("[ENV] Warning: .env not found, using fallback values")