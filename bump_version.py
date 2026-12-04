
import json
import re
from pathlib import Path

plugin_file = Path(__file__).parent / "plugin.json"

# Read the current plugin version
data = json.loads(plugin_file.read_text(encoding="utf-8"))
old_version = data["version"]

# Validate semantic versioning
match = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", old_version)

if not match:
    raise ValueError(f"Invalid version format: {old_version}")

major, minor, patch = map(int, match.groups())

# Increment patch version
new_version = f"{major}.{minor}.{patch + 1}"

# Change only the version field, preserving the rest of the file
content = plugin_file.read_text(encoding="utf-8")

pattern = r'("version"\s*:\s*")' + re.escape(old_version) + r'(")'
content, count = re.subn(
    pattern,
    lambda m: m.group(1) + new_version + m.group(2),
    content,
    count=1
)

if count != 1:
    raise RuntimeError("Could not update plugin.json")

plugin_file.write_text(content, encoding="utf-8")

print(f"AGMM version: {old_version} -> {new_version}")
