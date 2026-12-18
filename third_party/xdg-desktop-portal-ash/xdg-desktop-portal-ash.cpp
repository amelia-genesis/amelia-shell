#include <cstdio>
#include <string>
#include <vector>

#include "daemon.h"
#include "portal.h"

namespace {

int RunSelfTest() {
  ash::PortalDaemon daemon;
  daemon.Initialize();

  std::printf("xdg-desktop-portal-ash self-test\n");

  const std::string session = daemon.ScreenCastCreateSession();
  std::printf("ScreenCast.CreateSession() -> %s\n", session.c_str());
  if (session.empty() || session.front() != '/') {
    std::printf("FAIL: ScreenCast.CreateSession must return a session object path\n");
    return 1;
  }

  const std::string xml = daemon.GenerateIntrospectionXML();
  static const char* const kRequiredInterfaces[] = {
      "org.freedesktop.impl.portal.ScreenCast",
      "org.freedesktop.impl.portal.Session",
      "org.freedesktop.impl.portal.Request",
  };
  static const char* const kAbsentInterfaces[] = {
      "org.freedesktop.impl.portal.Settings",
      "org.freedesktop.impl.portal.Inhibit",
      "org.freedesktop.impl.portal.Wallpaper",
      "org.freedesktop.impl.portal.GlobalShortcuts",
      "org.freedesktop.impl.portal.PickColor",
  };
  bool xml_ok = xml.rfind("<node>", 0) == 0;
  for (const char* iface : kRequiredInterfaces) {
    if (xml.find(iface) == std::string::npos) {
      std::printf("FAIL: introspection XML is missing %s\n", iface);
      xml_ok = false;
    }
  }
  for (const char* iface : kAbsentInterfaces) {
    if (xml.find(iface) != std::string::npos) {
      std::printf("FAIL: introspection XML advertises %s\n", iface);
      xml_ok = false;
    }
  }
  std::printf("Introspection XML: %zu bytes; ScreenCast, Session and Request only: %s\n",
              xml.size(), xml_ok ? "yes" : "no");
  if (!xml_ok) {
    return 1;
  }

  std::printf("self-test: OK\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) {
    const std::string arg = argv[1];
    if (arg == "--self-test") return RunSelfTest();
    if (arg == "--help" || arg == "-h") {
      std::printf("Usage: %s [--self-test]\n", argv[0]);
      return 0;
    }
  }
  ash::PortalDaemon daemon;
  return ash::RunDaemon(&daemon);
}
