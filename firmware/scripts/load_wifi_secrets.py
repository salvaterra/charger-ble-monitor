Import("env")

from pathlib import Path

project_dir = Path(env["PROJECT_DIR"])
env_path = project_dir.parent / ".env"
header_path = project_dir / "include" / "wifi_secrets.h"

values = {}
if env_path.exists():
    for raw in env_path.read_text().splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[key.strip()] = value.strip().strip('"').strip("'")

ssid = values.get("SID") or values.get("SSID")
password = values.get("PWD") or values.get("PASSWORD")
if not ssid or password is None:
    raise SystemExit("Missing SID/SSID or PWD/PASSWORD in .env")

def c_escape(text):
    return text.replace("\\", "\\\\").replace('"', '\\"')

header_path.parent.mkdir(parents=True, exist_ok=True)
header_path.write_text(
    "#pragma once\n"
    f'#define HOME_SSID "{c_escape(ssid)}"\n'
    f'#define HOME_PASSWORD "{c_escape(password)}"\n'
)
print(f"Loaded Wi-Fi SSID {ssid} from .env")
