import configparser
import json
import re
import pathlib
import sys

root = pathlib.Path(__file__).resolve().parents[1]
capabilities_path = root / "docs/amelia/capabilities.json"
baseline_path = root / "docs/amelia/upstream-baseline.json"
portal_path = root / "third_party/xdg-desktop-portal-ash/ash.portal"
config_path = root / "third_party/xdg-desktop-portal-ash/ash-portals.conf"
source_path = root / "third_party/xdg-desktop-portal-ash/portal.cpp"


def fail(message):
    print(message, file=sys.stderr)
    return 1


try:
    capabilities = json.loads(capabilities_path.read_text())
    baseline = json.loads(baseline_path.read_text())
except (OSError, json.JSONDecodeError) as error:
    raise SystemExit(fail(f"cannot read contract records: {error}"))

if baseline.get("provenance_status") not in {"resolved", "unresolved"}:
    raise SystemExit(fail("invalid provenance_status"))
if baseline["provenance_status"] == "unresolved" and baseline.get("upstream_commit") is not None:
    raise SystemExit(fail("unresolved provenance must retain a null upstream_commit"))
version = dict(line.split("=", 1) for line in (root / "chrome/VERSION").read_text().splitlines())
if baseline.get("chromium_version") != ".".join(version[key] for key in ("MAJOR", "MINOR", "BUILD", "PATCH")):
    raise SystemExit(fail("Chromium version does not match baseline"))
if capabilities.get("schema_version") != 1:
    raise SystemExit(fail("capabilities schema_version must be 1"))
if baseline.get("provenance_status") != "resolved" or not baseline.get("upstream_commit"):
    if "--import" in sys.argv:
        raise SystemExit(fail("imports blocked because upstream provenance is unresolved"))
    print("upstream provenance unresolved; local contract checks remain enabled")

portal = portal_path.read_text()
config = configparser.ConfigParser()
config.read(config_path)
source = source_path.read_text()
advertised = set(filter(None, portal.split("Interfaces=", 1)[1].splitlines()[0].rstrip(";").split(";")))
if not re.search(r'const char PortalDaemon::kInterfaceScreenCast\[\]', source):
    raise SystemExit(fail("ScreenCast interface definition missing"))
if "kInterfaceGlobalShortcuts" in source:
    raise SystemExit(fail("unaudited GlobalShortcuts interface remains in portal source"))
audited_interfaces = {
    "org.freedesktop.impl.portal.ScreenCast",
    "org.freedesktop.impl.portal.Settings",
    "org.freedesktop.impl.portal.Screenshot",
    "org.freedesktop.impl.portal.Wallpaper",
    "org.freedesktop.impl.portal.Inhibit",
}
for interface in audited_interfaces:
    constant = "kInterface" + interface.rsplit(".", 1)[1]
    if not re.search(rf'const char PortalDaemon::{constant}\[\] =\s*"{re.escape(interface)}";', source):
        raise SystemExit(fail(f"advertised interface {interface} has no daemon definition"))
    if f"xml += {constant};" not in source:
        raise SystemExit(fail(f"advertised interface {interface} is not in daemon introspection"))
if advertised != audited_interfaces:
    raise SystemExit(fail(f"portal advertisement mismatch: advertised={sorted(advertised)}, audited={sorted(audited_interfaces)}"))
if any(config.get("preferred", key, fallback=None) != "gtk" for key in ("default", "org.freedesktop.impl.portal.FileChooser", "org.freedesktop.impl.portal.AppChooser")):
    raise SystemExit(fail("GTK FileChooser and AppChooser fallback routes must remain configured"))
if config.get("preferred", "org.freedesktop.impl.portal.ScreenCast", fallback=None) != "ash":
    raise SystemExit(fail("Ash ScreenCast route must remain configured"))
if config.get("preferred", "org.freedesktop.impl.portal.Settings", fallback=None) != "ash;gtk":
    raise SystemExit(fail("Ash Settings chained route must remain configured"))
if any(config.get("preferred", key, fallback=None) != "ash" for key in ("org.freedesktop.impl.portal.Screenshot", "org.freedesktop.impl.portal.Wallpaper", "org.freedesktop.impl.portal.Inhibit")):
    raise SystemExit(fail("Ash Wave 1 portal routes must remain configured"))
allowed_routes = {
    "default",
    "org.freedesktop.impl.portal.filechooser",
    "org.freedesktop.impl.portal.appchooser",
    "org.freedesktop.impl.portal.screencast",
    "org.freedesktop.impl.portal.settings",
    "org.freedesktop.impl.portal.screenshot",
    "org.freedesktop.impl.portal.wallpaper",
    "org.freedesktop.impl.portal.inhibit",
}
if {key.lower() for key in config["preferred"].keys()} - allowed_routes:
    raise SystemExit(fail("unsupported portal routes must remain unconfigured"))
entries = capabilities.get("capabilities")
if not isinstance(entries, list) or not entries:
    raise SystemExit(fail("capabilities must be a nonempty list"))
audited_portal_ids = {
    "portal.file-chooser",
    "portal.app-chooser",
    "portal.screencast",
    "portal.settings",
    "portal.screenshot",
    "portal.wallpaper",
    "portal.inhibit",
}
ids = set()
for entry in entries:
    if not {"id", "state", "provider", "evidence"} <= entry.keys() or entry["id"] in ids:
        raise SystemExit(fail("capability fields are missing or ids are duplicated"))
    ids.add(entry["id"])
    if entry["id"].startswith("portal.") and entry["id"] not in audited_portal_ids and entry["state"] != "unavailable":
        raise SystemExit(fail(f"unaudited portal capability {entry['id']} must be unavailable"))
    if entry.get("state") not in {"supported", "unavailable", "unverified"}:
        raise SystemExit(fail(f"invalid state for {entry.get('id')}"))
    if entry["id"] in {"portal.screencast", "portal.settings", "portal.screenshot", "portal.wallpaper", "portal.inhibit"}:
        if entry["state"] not in {"unverified", "supported"}:
            raise SystemExit(fail(f"{entry['id']} must be unverified or supported"))
        if entry.get("provider") != "xdg-desktop-portal-ash":
            raise SystemExit(fail(f"{entry['id']} provider must be xdg-desktop-portal-ash"))
        evidence = entry.get("evidence") or []
        if not evidence or any(not (root / path).exists() for path in evidence):
            raise SystemExit(fail(f"{entry['id']} lacks existing routing evidence"))
    if entry["state"] == "supported":
        evidence = entry.get("evidence") or []
        if not evidence or any(not (root / path).exists() for path in evidence):
            raise SystemExit(fail(f"supported capability {entry.get('id')} lacks existing evidence"))
print("desktop contract verified")
