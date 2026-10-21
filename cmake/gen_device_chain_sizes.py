"""Generate sizes for device-create pNext structures declared by these headers."""
import pathlib
import re
import sys
import xml.etree.ElementTree as ET

registry = ET.parse(sys.argv[1]).getroot()
core = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8")
declared = set(re.findall(r"typedef struct (\w+)\s*\{", core))
protected = set()
for extension in registry.findall("./extensions/extension"):
    if extension.get("platform") or extension.get("provisional") == "true":
        protected.update(t.get("name") for t in extension.findall("./require/type"))
rows = ["// Generated from the matching Vulkan registry; do not edit."]
seen = set()
for struct in registry.findall("./types/type"):
    name = struct.get("name")
    if (struct.get("category") != "struct" or name not in declared or name in protected
            or "VkDeviceCreateInfo" not in struct.get("structextends", "").split(",")):
        continue
    for member in struct.findall("member"):
        tag = member.get("values")
        if member.findtext("name") == "sType" and tag and tag not in seen:
            rows.append(f"case {tag}: return sizeof({name});")
            seen.add(tag)
pathlib.Path(sys.argv[3]).write_text("\n".join(rows) + "\n", encoding="utf-8", newline="\n")
