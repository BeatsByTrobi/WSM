// App launch commands and messages (runtime_desktop.hpp). Portable: no Windows APIs.
// Optional argv[1]: a POSIX shell used to syntax-check (`-n`) every generated guest command.
#include "wsm/runtime_desktop.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

#define CHECK(x) do { if (!(x)) { std::cerr << "App launch test failed at " << __LINE__ << ": " #x "\n"; return 1; } } while (0)

namespace {
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// Parses (never runs) a guest command with the given shell.
bool shell_parses(const std::string& shell, const std::string& command) {
    if (shell.empty()) return true;
    const std::string file = "wsm_app_launch_test_command.sh";
    { std::ofstream out(file, std::ios::trunc); out << command << "\n"; }
    const std::string run = "\"" + shell + "\" -n " + file;
    const int rc = std::system(run.c_str());
    std::remove(file.c_str());
    return rc == 0;
}
}

int main(int argc, char** argv) {
    using namespace wsm::runtime;
    const std::string shell = argc > 1 ? argv[1] : "";

    // Without a usable bundle path: the bundle identifier, as before.
    const auto by_id = app_launch_command("com.example.orbit", "");
    CHECK(by_id == gui_open_command("com.example.orbit"));
    CHECK(has(by_id, "/usr/bin/open -b 'com.example.orbit'"));
    CHECK(app_launch_command("com.example.orbit", "/tmp/Orbit.app") == by_id);   // not a guest app path
    CHECK(app_launch_command("com.example.orbit", "/Applications/../etc.app") == by_id);

    // With the bundle path: the bundle itself, quarantine cleared, Apple-silicon-only refused,
    // LaunchServices re-registered when the first open fails. All inside one subshell so an
    // exit never ends the persistent shell session that runs it.
    const auto by_path = app_launch_command("com.example.orbit", "/Applications/Orbit Browser.app");
    CHECK(by_path.front() == '(' && by_path.back() == ')');
    CHECK(has(by_path, "P='/Applications/Orbit Browser.app'"));
    CHECK(has(by_path, "xattr -dr com.apple.quarantine \"$P\""));
    CHECK(has(by_path, "/usr/bin/file -b \"$P/Contents/MacOS/$E\""));
    CHECK(has(by_path, "*x86_64*) ;;"));
    CHECK(has(by_path, "WSM_ARM64_ONLY"));
    CHECK(has(by_path, "exit " + std::to_string(kLaunchArm64Only)));
    CHECK(has(by_path, "/usr/bin/open '/Applications/Orbit Browser.app'"));
    CHECK(has(by_path, "lsregister -f \"$P\""));
    CHECK(has(by_path, "/usr/bin/open -b 'com.example.orbit'"));      // bundle moved away: by identifier
    CHECK(shell_parses(shell, by_path));

    // Quotes in a name stay inside the quoted argument.
    const auto quoted = app_launch_command("com.example.q", "/Applications/Bob's Browser.app");
    CHECK(has(quoted, "P='/Applications/Bob'\\''s Browser.app'"));
    CHECK(shell_parses(shell, quoted));

    // System apps: no quarantine change outside /Applications, still opened by path.
    const auto finder = app_launch_command("com.apple.finder", "/System/Library/CoreServices/Finder.app");
    CHECK(has(finder, "case \"$P\" in /Applications/*)"));
    CHECK(has(finder, "/usr/bin/open '/System/Library/CoreServices/Finder.app'"));
    CHECK(shell_parses(shell, finder));

    const auto running = app_running_command("/Applications/Orbit Browser.app");
    CHECK(has(running, "ps -axo comm="));
    CHECK(has(running, "grep -qF -- \"$P/Contents/MacOS/\""));
    CHECK(has(running, "echo \"CRASH $R\""));
    CHECK(running.front() == '(' && running.back() == ')');
    CHECK(shell_parses(shell, running));

    // What a failed open means for the user, and whether retrying can help.
    CHECK(launch_failure_permanent(kLaunchArm64Only, "WSM_ARM64_ONLY Mach-O 64-bit executable arm64"));
    const auto arm = launch_failure_message("Orbit Browser", kLaunchArm64Only, "WSM_ARM64_ONLY Mach-O 64-bit executable arm64");
    CHECK(has(arm, "Orbit Browser is built only for Apple silicon"));
    CHECK(has(arm, "Intel or Universal version of Orbit Browser"));
    const auto missing = "Unable to find application with identifier com.example.orbit";
    CHECK(launch_failure_permanent(1, missing));
    CHECK(has(launch_failure_message("Orbit", 1, missing), "isn't installed in macOS anymore"));
    const auto incompatible = "The application cannot be opened. error -10669";
    CHECK(launch_failure_permanent(1, incompatible));
    CHECK(has(launch_failure_message("Orbit", 1, incompatible), "can't run on this Mac"));
    CHECK(has(launch_failure_message("Orbit", 1, "LSOpenURLsWithRole() failed with error -10810"), "missing or damaged"));
    CHECK(!launch_failure_permanent(1, "LSOpenURLsWithRole() failed with error -600"));
    CHECK(!launch_failure_permanent(255, ""));
    CHECK(launch_failure_message("", 255, "") == "This app couldn't be opened (exit 255).");
    CHECK(launch_failure_message("Orbit", 1, "first line\nsecond line") == "Orbit couldn't be opened: first line");
    CHECK(launch_failure_message("Orbit", 1, std::string(300, 'x')).size() < 240);

    // Architecture tokens from `file -b` of the main executable.
    CHECK(std::string(arch_token_from_file_description(
        "Mach-O universal binary with 2 architectures: [x86_64:Mach-O 64-bit executable x86_64] [arm64]")) == "universal");
    CHECK(std::string(arch_token_from_file_description("Mach-O 64-bit executable x86_64")) == "x86_64");
    CHECK(std::string(arch_token_from_file_description("Mach-O 64-bit executable arm64")) == "arm64");
    CHECK(std::string(arch_token_from_file_description("Bourne-Again shell script text executable")) == "unknown");

    // Desktop mode settings inside macOS: on shows the Dock and desktop and keeps a flag the
    // window reporter honours; off restores per-app mode; cleanup acts only on the flag.
    const auto on = desktop_mode_guest_command(true);
    CHECK(has(on, "touch \"$HOME/Library/Application Support/WSM/desktop-mode\""));
    CHECK(has(on, "com.apple.dock autohide -bool false"));
    CHECK(has(on, "killall Dock 2>/dev/null; }") && has(on, "killall Finder 2>/dev/null; }"));   // only on change
    CHECK(has(on, "com.apple.finder CreateDesktop -bool true"));
    CHECK(has(on, "Desktop Pictures"));
    CHECK(shell_parses(shell, on));
    const auto off = desktop_mode_guest_command(false);
    CHECK(has(off, "rm -f \"$HOME/Library/Application Support/WSM/desktop-mode\""));
    CHECK(has(off, "com.apple.dock autohide -bool true"));
    CHECK(has(off, "autohide-delay -float 86400"));
    CHECK(has(off, "com.apple.finder CreateDesktop -bool false"));
    CHECK(has(off, "backdrop.png"));
    CHECK(shell_parses(shell, off));
    const auto cleanup = desktop_mode_cleanup_command();
    CHECK(cleanup.rfind("[ -e \"$HOME/Library/Application Support/WSM/desktop-mode\" ] && {", 0) == 0);
    CHECK(shell_parses(shell, cleanup));

    std::cout << "App launch tests passed\n";
    return 0;
}
