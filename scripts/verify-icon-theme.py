#!/usr/bin/env python3
import argparse
import configparser
import os
import sys
import xml.etree.ElementTree as ET


def validate_theme(theme_dir: str, base_dir: str | None = None) -> list[str]:
    errors: list[str] = []
    index_path = os.path.join(theme_dir, "index.theme")
    if not os.path.isfile(index_path):
        return [f"{theme_dir}: missing index.theme"]

    cfg = configparser.ConfigParser(interpolation=None)
    cfg.read(index_path, encoding="utf-8")
    if "Icon Theme" not in cfg:
        return [f"{index_path}: missing [Icon Theme] section"]

    theme_name = os.path.basename(os.path.normpath(theme_dir))
    inherits_raw = cfg["Icon Theme"].get("Inherits", "")
    inherits = [p.strip() for p in inherits_raw.split(",") if p.strip()]
    if theme_name in inherits:
        errors.append(f"{index_path}: self-cycle in Inherits={inherits_raw}")

    dirs_raw = cfg["Icon Theme"].get("Directories", "")
    declared = [d.strip() for d in dirs_raw.split(",") if d.strip()]
    if not declared:
        errors.append(f"{index_path}: empty Directories")
    for rel_dir in declared:
        if rel_dir not in cfg:
            errors.append(f"{index_path}: missing section [{rel_dir}]")
        full_dir = os.path.join(theme_dir, rel_dir)
        base_sub = os.path.join(base_dir, rel_dir) if base_dir else None
        if not os.path.isdir(full_dir) and not (
            base_sub and os.path.isdir(base_sub)
        ):
            errors.append(f"{theme_dir}: missing declared directory {rel_dir}")

    for root, _, files in os.walk(theme_dir):
        for fname in files:
            fpath = os.path.join(root, fname)
            if os.path.islink(fpath) and not os.path.exists(fpath):
                errors.append(f"{fpath}: broken symlink")
                continue
            if fname.endswith(".svg"):
                try:
                    tree = ET.parse(fpath)
                    tag = tree.getroot().tag
                    if not tag.endswith("svg"):
                        errors.append(f"{fpath}: root element is {tag}, not svg")
                except ET.ParseError as exc:
                    errors.append(f"{fpath}: invalid XML ({exc})")
    return errors


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", default=None)
    parser.add_argument("themes", nargs="+")
    args = parser.parse_args()

    all_errors: list[str] = []
    for path in args.themes:
        all_errors.extend(validate_theme(path, args.base))
    if all_errors:
        for err in all_errors:
            print(err, file=sys.stderr)
        return 1
    print(f"Verified {len(args.themes)} icon theme(s) with 0 errors.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
