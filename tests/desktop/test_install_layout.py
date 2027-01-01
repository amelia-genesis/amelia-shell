import os
import pathlib
import re
import shlex
import shutil
import stat
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
INSTALL = ROOT / "scripts/install-prefix.sh"
SESSION = ROOT / "debian/bin/amelia-session"
PACKAGE_VERSION = re.match(
    r"^[^ ]+ \(([^)]+)\)", (ROOT / "debian/changelog").read_text().splitlines()[0]
).group(1)

REQUIRED_LAYOUT = (
    "bin/amelia-shell",
    "bin/amelia-session",
    "bin/amelia-shell-ctl",
    "bin/amelia-wallpaper",
    "bin/sommelier",
    "lib/amelia-shell/amelia-shell",
    "lib/amelia-shell/amelia-store-ui",
    "lib/amelia-shell/libEGL.so",
    "lib/amelia-shell/icudtl.dat",
    "lib/amelia-shell/resources.pak",
    "lib/amelia-shell/vk_swiftshader_icd.json",
    "libexec/xdg-desktop-portal-ash",
    "share/applications/amelia-settings.desktop",
    "share/applications/amelia-store.desktop",
    "share/applications/amelia-wallpaper.desktop",
    "share/wayland-sessions/amelia-shell.desktop",
    "share/xdg-desktop-portal/portals/ash.portal",
    "share/xdg-desktop-portal/ash-portals.conf",
    "lib/systemd/user/xdg-desktop-portal-ash.service",
    "share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service",
    "share/icons/Amelia-Icons/index.theme",
    "share/icons/Amelia-Icons-Dark/index.theme",
    "share/amelia-shell/install-manifest.txt",
)


class InstallLayoutTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(
            prefix="amelia install layout ", dir="/tmp"
        )
        self.addCleanup(self.temp.cleanup)
        self.base = pathlib.Path(self.temp.name)
        self.destdir = self.base / "staged root"
        self.out_dir = self.base / "build output" / "Amelia"
        self.home = self.base / "home directory"
        self.config_home = self.base / "config home"
        self.data_home = self.base / "data home"
        self.state_home = self.base / "state home"
        self.create_build_output()

    def create_build_output(self):
        self.out_dir.mkdir(parents=True)
        for name in (
            "amelia-shell",
            "amelia-store-ui",
            "helpers/sommelier",
            "helpers/xdg-desktop-portal-ash",
        ):
            path = self.out_dir / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("#!/bin/sh\nexit 0\n")
            path.chmod(0o755)
        for name in (
            "libEGL.so",
            "icudtl.dat",
            "resources.pak",
            "vk_swiftshader_icd.json",
        ):
            (self.out_dir / name).write_text("fixture\n")

    def base_env(self, extra=None):
        env = dict(os.environ)
        env.update(
            HOME=str(self.home),
            XDG_CONFIG_HOME=str(self.config_home),
            XDG_DATA_HOME=str(self.data_home),
            XDG_STATE_HOME=str(self.state_home),
            XDG_CACHE_HOME=str(self.base / "cache home"),
        )
        if extra:
            env.update(extra)
        return env

    def run_install(self, prefix="/usr", extra_env=None):
        env = self.base_env(
            {
                "DESTDIR": str(self.destdir),
                "PREFIX": prefix,
                "LIBDIR": "auto",
                "LIBEXECDIR": "/usr/libexec",
                "OUT_DIR": str(self.out_dir),
                "AMELIA_STAGE_PAM": "0",
            }
        )
        env.pop("LIBDIR")
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            ["bash", str(INSTALL)],
            cwd=ROOT,
            env=env,
            text=True,
            capture_output=True,
            timeout=120,
        )

    def manifest_entries(self, staged):
        manifest = staged / "usr/share/amelia-shell/install-manifest.txt"
        self.assertTrue(manifest.is_file(), "staged install manifest is missing")
        entries = []
        metadata = {}
        for line in manifest.read_text().splitlines():
            if not line or line.startswith("#"):
                continue
            if "=" in line and line.split("=", 1)[0] in ("prefix", "package_version"):
                key, value = line.split("=", 1)
                metadata[key] = value
                continue
            entries.append(line)
        return metadata, entries

    def snapshot(self, root, excluded):
        state = {}
        excluded = pathlib.Path(excluded)
        for path in sorted(root.rglob("*")):
            if path == excluded or excluded in path.parents:
                continue
            relative = str(path.relative_to(root))
            if path.is_symlink():
                state[relative] = ("link", os.readlink(path))
            elif path.is_dir():
                state[relative] = ("dir",)
            else:
                state[relative] = (
                    "file",
                    path.read_bytes(),
                    stat.S_IMODE(path.stat().st_mode),
                )
        return state

    def write_sentinel(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return text

    def test_destdir_contains_required_binaries_resources_and_portals(self):
        result = self.run_install(extra_env={"AMELIA_STAGE_PAM": "1"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        staged = self.destdir / "usr"
        self.assertTrue(staged.is_dir())
        for relative in REQUIRED_LAYOUT:
            path = staged / relative
            self.assertTrue(
                path.exists() or path.is_symlink(),
                f"required staged path is missing: {relative}",
            )
        self.assertEqual(
            os.readlink(staged / "bin/amelia-shell"),
            "../lib/amelia-shell/amelia-shell",
        )
        self.assertTrue((self.destdir / "etc/pam.d/amelia-shell").is_file())
        ash_portal = (staged / "share/xdg-desktop-portal/portals/ash.portal").read_text()
        for iface in (
            "org.freedesktop.impl.portal.ScreenCast",
            "org.freedesktop.impl.portal.Settings",
            "org.freedesktop.impl.portal.Screenshot",
            "org.freedesktop.impl.portal.Wallpaper",
            "org.freedesktop.impl.portal.Inhibit",
        ):
            self.assertIn(iface, ash_portal)
        routes = (staged / "share/xdg-desktop-portal/ash-portals.conf").read_text()
        self.assertIn("default=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.FileChooser=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.AppChooser=gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.ScreenCast=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Settings=ash;gtk", routes)
        self.assertIn("org.freedesktop.impl.portal.Screenshot=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Wallpaper=ash", routes)
        self.assertIn("org.freedesktop.impl.portal.Inhibit=ash", routes)
        self.assertIn(
            "ExecStart=/usr/libexec/xdg-desktop-portal-ash",
            (staged / "lib/systemd/user/xdg-desktop-portal-ash.service").read_text(),
        )
        self.assertIn(
            "Exec=/usr/libexec/xdg-desktop-portal-ash",
            (
                staged
                / "share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"
            ).read_text(),
        )
        metadata, entries = self.manifest_entries(self.destdir)
        self.assertEqual(metadata.get("prefix"), "/usr")
        self.assertEqual(metadata.get("package_version"), PACKAGE_VERSION)
        prefix_root = metadata.get("prefix", "").lstrip("/")
        for relative in REQUIRED_LAYOUT:
            self.assertIn(f"{prefix_root}/{relative}", entries)
        self.assertIn("etc/pam.d/amelia-shell", entries)

    def test_install_does_not_write_outside_destdir(self):
        outside = self.base / "outside sentinel"
        sentinel = self.write_sentinel(outside / "keep.txt", "host settings\n")
        before = self.snapshot(self.base, self.destdir)
        result = self.run_install(extra_env={"AMELIA_STAGE_PAM": "1"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        after = self.snapshot(self.base, self.destdir)
        self.assertEqual(before, after, "install wrote outside DESTDIR")
        self.assertEqual((outside / "keep.txt").read_text(), sentinel)
        self.assertTrue((self.destdir / "etc/pam.d/amelia-shell").is_file())
        escaped = self.base / "escaped"
        result = self.run_install(prefix="/usr/../../escaped")
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertFalse(escaped.exists(), "install escaped the staged root")
        self.assertIn("outside DESTDIR", result.stderr)

    def test_old_user_settings_survive_migration(self):
        gtk3 = self.config_home / "gtk-3.0"
        gtk4 = self.config_home / "gtk-4.0"
        gtk3.mkdir(parents=True)
        gtk4.mkdir(parents=True)
        host_gtk3_ini = self.write_sentinel(
            gtk3 / "settings.ini",
            "[Settings]\n"
            "gtk-theme-name=Adwaita\n"
            "gtk-icon-theme-name=Amelia-Icons\n"
            "gtk-font-name=Cantarell 11\n"
            "gtk-application-prefer-dark-theme=0\n",
        )
        host_gtk4_ini = self.write_sentinel(
            gtk4 / "settings.ini",
            "[Settings]\n"
            "gtk-icon-theme-name=Amelia-Icons-Dark\n"
            "gtk-font-name=Inter 10\n",
        )
        host_gtk3_css = self.write_sentinel(
            gtk3 / "gtk.css",
            '@import url("resource:///org/gtk/libgtk/theme/Adwaita/gtk-contained.css");\n'
            '@import url("amelia-md3.css");\n'
            "window { background: #123456; }\n",
        )
        host_gtk4_css = self.write_sentinel(
            gtk4 / "gtk.css",
            '@import url("amelia-md3.css");\n'
            "button { border-radius: 4px; }\n",
        )
        amelia_colors = self.config_home / "amelia-shell/foot/amelia-colors.ini"
        self.write_sentinel(amelia_colors, "[colors-dark]\nbackground=101010\n")
        generated_foot = self.config_home / "amelia-shell/foot/foot.ini"
        self.write_sentinel(
            generated_foot,
            f"include={amelia_colors}\n\n[main]\nfont=monospace:size=11\n",
        )
        host_foot = self.config_home / "foot/foot.ini"
        host_foot_text = self.write_sentinel(
            host_foot,
            "[main]\n"
            "font=monospace:size=12\n"
            "include=/home/limorina/theme.ini\n"
            f"include={amelia_colors}\n",
        )
        self.write_sentinel(gtk3 / "amelia-md3.css", "window { color: red; }\n")
        self.write_sentinel(
            self.config_home / "amelia-shell/fontconfig/fonts.conf",
            "<fontconfig></fontconfig>\n",
        )
        for version in ("qt5ct", "qt6ct"):
            self.write_sentinel(
                self.config_home / f"amelia-shell/{version}/{version}.conf",
                "[Appearance]\n",
            )
            self.write_sentinel(
                self.config_home
                / f"amelia-shell/{version}/colors/amelia-md3.conf",
                "[ColorScheme]\n",
            )
        self.write_sentinel(
            self.config_home / "amelia-shell/kdeglobals", "[General]\n"
        )
        theme_dir = self.data_home / "amelia-shell/themes/Amelia-MD3"
        self.write_sentinel(theme_dir / "index.theme", "[Desktop Entry]\n")
        self.write_sentinel(theme_dir / "gtk-3.0/gtk.css", "window {}\n")
        state_text = '{\n  "ash.personalization.ui_font": "Cantarell",\n  "wifi": "keep"\n}\n'
        state_path = self.config_home / "amelia-shell/settings-state.json"
        self.write_sentinel(state_path, state_text)
        fake_bin = self.base / "fake bin with space"
        fake_bin.mkdir()
        log = self.base / "gsettings.log"
        fake_gsettings = fake_bin / "gsettings"
        fake_gsettings.write_text(
            "#!/bin/sh\n"
            'printf "%s\\n" "$*" >> "$GSETTINGS_LOG"\n'
            'case "$*" in\n'
            '  *"get org.gnome.desktop.interface icon-theme"*) printf "%s\\n" "\'Amelia-Icons\'" ;;\n'
            '  *"get org.gnome.desktop.interface font-name"*) printf "%s\\n" "\'Cantarell 11\'" ;;\n'
            "  *) exit 1 ;;\n"
            "esac\n"
        )
        fake_gsettings.chmod(0o755)
        env = self.base_env(
            {
                "PATH": str(fake_bin) + os.pathsep + os.environ.get("PATH", ""),
                "GSETTINGS_LOG": str(log),
            }
        )
        result = subprocess.run(
            [str(SESSION), "--restore-gnome"],
            cwd=ROOT,
            env=env,
            text=True,
            capture_output=True,
            timeout=60,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((gtk3 / "settings.ini").is_file())
        migrated_gtk3 = (gtk3 / "settings.ini").read_text()
        self.assertIn("gtk-theme-name=Adwaita", migrated_gtk3)
        self.assertIn("gtk-font-name=Cantarell 11", migrated_gtk3)
        self.assertIn("gtk-application-prefer-dark-theme=0", migrated_gtk3)
        self.assertNotIn("Amelia-Icons", migrated_gtk3)
        self.assertNotIn("Amelia-MD3", migrated_gtk3)
        self.assertTrue((gtk4 / "settings.ini").is_file())
        migrated_gtk4 = (gtk4 / "settings.ini").read_text()
        self.assertIn("gtk-font-name=Inter 10", migrated_gtk4)
        self.assertNotIn("Amelia-Icons", migrated_gtk4)
        self.assertEqual((gtk3 / "gtk.css").read_text(), host_gtk3_css.replace(
            '@import url("amelia-md3.css");\n', ""
        ))
        self.assertEqual((gtk4 / "gtk.css").read_text(), host_gtk4_css.replace(
            '@import url("amelia-md3.css");\n', ""
        ))
        self.assertFalse((gtk3 / "amelia-md3.css").exists())
        self.assertTrue(host_foot.is_file())
        migrated_foot = host_foot.read_text()
        self.assertIn("font=monospace:size=12", migrated_foot)
        self.assertIn("include=/home/limorina/theme.ini", migrated_foot)
        self.assertNotIn(str(amelia_colors), migrated_foot)
        self.assertFalse(amelia_colors.exists())
        self.assertTrue(
            not generated_foot.exists()
            or str(amelia_colors) not in generated_foot.read_text()
        )
        self.assertFalse((self.config_home / "amelia-shell/fontconfig/fonts.conf").exists())
        for version in ("qt5ct", "qt6ct"):
            self.assertFalse(
                (
                    self.config_home
                    / f"amelia-shell/{version}/colors/amelia-md3.conf"
                ).exists()
            )
            self.assertFalse(
                (self.config_home / f"amelia-shell/{version}/{version}.conf").exists()
            )
        self.assertFalse((self.config_home / "amelia-shell/kdeglobals").exists())
        self.assertFalse(theme_dir.exists())
        self.assertEqual(state_path.read_text(), state_text)
        calls = log.read_text()
        self.assertIn("reset org.gnome.desktop.interface icon-theme", calls)
        self.assertNotIn("reset org.gnome.desktop.interface font-name", calls)
        self.assertNotIn("set org.gnome.desktop.interface", calls.replace("reset ", ""))

    def test_uninstall_preserves_user_files(self):
        result = self.run_install(extra_env={"AMELIA_STAGE_PAM": "1"})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        staged = self.destdir / "usr"
        metadata, entries = self.manifest_entries(self.destdir)
        self.assertEqual(metadata.get("package_version"), PACKAGE_VERSION)
        self.assertNotIn(str(self.home), "\n".join(entries))
        for relative in entries:
            pure = pathlib.PurePath(relative)
            self.assertFalse(pure.is_absolute())
            self.assertNotIn("..", pure.parts)
            path = self.destdir / relative
            self.assertTrue(path.exists() or path.is_symlink(), relative)
        user_files = {
            self.home / "keep.txt": "home sentinel\n",
            self.config_home / "gtk-3.0/settings.ini": "[Settings]\ngtk-theme-name=Adwaita\n",
            self.config_home / "amelia-shell/settings-state.json": '{"keep": true}\n',
            self.data_home / "amelia-shell/themes/Amelia-MD3/index.theme": "[Desktop Entry]\n",
            self.state_home / "amelia-shell/amelia-shell.log": "session log\n",
        }
        for path, text in user_files.items():
            self.write_sentinel(path, text)
        for relative in entries:
            path = self.destdir / relative
            if path.is_symlink() or path.is_file():
                path.unlink()
        for directory in sorted(
            (path for path in self.destdir.rglob("*") if path.is_dir()),
            key=lambda path: len(path.parts),
            reverse=True,
        ):
            if not any(directory.iterdir()):
                directory.rmdir()
        self.assertFalse(
            [
                path
                for path in self.destdir.rglob("*")
                if path.is_file() or path.is_symlink()
            ]
        )
        for path, text in user_files.items():
            self.assertEqual(path.read_text(), text)
        self.assertTrue((self.home / "keep.txt").is_file())
        self.assertTrue((self.config_home / "gtk-3.0/settings.ini").is_file())
        self.assertTrue((self.config_home / "amelia-shell/settings-state.json").is_file())
        self.assertTrue((self.data_home / "amelia-shell/themes/Amelia-MD3/index.theme").is_file())
        self.assertTrue((self.state_home / "amelia-shell/amelia-shell.log").is_file())

    def test_restore_preserves_file_when_filter_fails(self):
        gtk3 = self.config_home / "gtk-3.0"
        gtk3.mkdir(parents=True)
        sentinel = self.write_sentinel(
            gtk3 / "gtk.css",
            '@import url("amelia-md3.css");\n'
            "window { background: #123456; }\n",
        )
        fake_bin = self.base / "fake bin with space"
        fake_bin.mkdir()
        real_grep = shutil.which("grep")
        self.assertIsNotNone(real_grep)
        fake_grep = fake_bin / "grep"
        fake_grep.write_text(
            "#!/bin/sh\n"
            'for arg in "$@"; do\n'
            '  if [ "$arg" = "$FAIL_GREP_FILE" ]; then exit 2; fi\n'
            "done\n"
            f'exec {shlex.quote(real_grep)} "$@"\n'
        )
        fake_grep.chmod(0o755)
        fake_gsettings = fake_bin / "gsettings"
        fake_gsettings.write_text("#!/bin/sh\nexit 1\n")
        fake_gsettings.chmod(0o755)
        env = self.base_env(
            {
                "PATH": str(fake_bin) + os.pathsep + os.environ.get("PATH", ""),
                "FAIL_GREP_FILE": str(gtk3 / "gtk.css"),
            }
        )
        result = subprocess.run(
            [str(SESSION), "--restore-gnome"],
            cwd=ROOT,
            env=env,
            text=True,
            capture_output=True,
            timeout=60,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertTrue((gtk3 / "gtk.css").is_file())
        self.assertEqual((gtk3 / "gtk.css").read_text(), sentinel)
        self.assertIn("leaving it unchanged", result.stderr)
        self.assertEqual(list(gtk3.glob("gtk.css.amelia.*")), [])

    def test_manifest_excludes_preexisting_prefix_files_without_destdir(self):
        prefix = self.base / "live prefix with space"
        preexisting = prefix / "share/amelia-shell/pre-existing-user-file.txt"
        preexisting_text = self.write_sentinel(preexisting, "keep\n")
        env = self.base_env(
            {
                "PREFIX": str(prefix),
                "LIBEXECDIR": str(prefix / "libexec"),
                "OUT_DIR": str(self.out_dir),
                "AMELIA_STAGE_PAM": "0",
            }
        )
        env.pop("DESTDIR", None)
        env.pop("LIBDIR", None)
        result = subprocess.run(
            ["bash", str(INSTALL)],
            cwd=ROOT,
            env=env,
            text=True,
            capture_output=True,
            timeout=120,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        manifest = prefix / "share/amelia-shell/install-manifest.txt"
        self.assertTrue(manifest.is_file())
        lines = manifest.read_text().splitlines()
        prefix_root = str(prefix).lstrip("/")
        self.assertIn(f"prefix={prefix}", lines)
        self.assertIn(f"package_version={PACKAGE_VERSION}", lines)
        self.assertNotIn("pre-existing-user-file.txt", "\n".join(lines))
        self.assertNotIn(
            str(preexisting).lstrip("/"),
            lines,
        )
        self.assertIn(f"{prefix_root}/bin/amelia-shell", lines)
        self.assertIn(f"{prefix_root}/share/amelia-shell/install-manifest.txt", lines)
        self.assertTrue((prefix / "bin/amelia-shell").is_symlink())
        self.assertEqual(preexisting.read_text(), preexisting_text)
