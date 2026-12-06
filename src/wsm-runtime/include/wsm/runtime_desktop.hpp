#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include "wsm/guest_app_path.hpp"

namespace wsm::runtime {
// BSD ps etime: mm:ss, hh:mm:ss, or days-hh:mm:ss.
inline int64_t desktop_elapsed_seconds(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    int64_t days = 0, total = 0, value = 0;
    int colons = 0; bool digits = false, has_days = false;
    for (char c : text) {
        if (c >= '0' && c <= '9') {
            value = value * 10 + c - '0'; digits = true;
            if (value > 1000000) return -1;
        } else if (c == '-' && digits && !has_days && colons == 0) {
            days = value; value = 0; digits = false; has_days = true;
        } else if (c == ':' && digits && colons < 2) {
            total = (total + value) * 60; value = 0; digits = false; ++colons;
        } else return -1;
    }
    if (!digits || colons == 0 || (has_days && colons != 2) || value >= 60) return -1;
    return days * 86400 + total + value;
}
// This watchdog only runs after runtime-ready, outside provisioning. Do not
// repeat the first-install migration deadline on every completed-runtime boot.
inline bool account_recovery_due(int64_t seconds) { return seconds >= 30; }
inline bool window_watcher_timed_out(int64_t quiet_ms, bool received_output) {
    return quiet_ms >= (received_output ? 15000 : 120000);
}
inline const char* desktop_probe_command() {
    return "P=$(pgrep -x UserAccountUpdater | head -n 1); "
           "if [ -n \"$P\" ]; then printf 'UAU %s ' \"$P\"; ps -p \"$P\" -o etime=; "
           "elif [ \"$(stat -f %Su /dev/console)\" = wsm ]; then "
           "pgrep -x Dock >/dev/null || launchctl kickstart gui/$(id -u)/com.apple.Dock.agent 2>/dev/null; "
           "pgrep -x Finder >/dev/null || launchctl kickstart gui/$(id -u)/com.apple.Finder 2>/dev/null; "
           "if pgrep -x Dock >/dev/null && pgrep -x Finder >/dev/null; then echo READY; else echo BOOTING; fi; "
           // The login window with no session (automatic login only happens at boot: after a
           // logout the runtime sat at "Your password is required to log in" for good).
           "elif [ \"$(stat -f %Su /dev/console)\" = root ] && L=$(pgrep -x loginwindow | tail -n 1) && [ -n \"$L\" ]; then "
           "printf 'LOGIN '; ps -p \"$L\" -o etime=; "
           "else echo BOOTING; fi";
}
inline std::string gui_open_command(const std::string& app) {
    const char* option = app.find('/') != std::string::npos ? "" : app.find('.') != std::string::npos ? "-b " : "-a ";
    return "sudo -n /bin/launchctl asuser $(id -u) /usr/bin/sudo -n -u \"$(id -un)\" /usr/bin/open " +
           std::string(option) + guest_shell_quote(app);
}
// Exit code of app_launch_command when the app has no Intel (x86_64) code: WSM's macOS runs on
// the PC's x86-64 processor, so an Apple-silicon-only build can never start there.
constexpr int kLaunchArm64Only = 86;

// Opens an installed app. With its bundle path, the bundle is opened directly: `open -b` only
// finds apps LaunchServices has already indexed, and a freshly copied bundle (or one whose
// identifier LaunchServices maps to a stale copy) then fails or opens nothing. Before opening,
// the quarantine flag is cleared from apps in /Applications (Gatekeeper's "downloaded from the
// internet" prompt would otherwise wait, unseen, in front of the app), and an app without
// x86_64 code is refused with kLaunchArm64Only instead of silently doing nothing.
// The command runs in a subshell, so its exit status never ends the caller's shell session.
inline std::string app_launch_command(const std::string& bundle_id, const std::string& bundle_path) {
    if (bundle_path.empty() || !is_guest_app_path(bundle_path)) return gui_open_command(bundle_id);
    const std::string q = guest_shell_quote(bundle_path);
    const std::string lsregister =
        "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister";
    return "( P=" + q + "; "
           "if [ ! -d \"$P\" ]; then " + gui_open_command(bundle_id) + "; exit $?; fi; "
           "case \"$P\" in /Applications/*) sudo -n /usr/bin/xattr -dr com.apple.quarantine \"$P\" 2>/dev/null;; esac; "
           "E=$(/usr/bin/defaults read \"$P/Contents/Info\" CFBundleExecutable 2>/dev/null); "
           "if [ -n \"$E\" ] && [ -f \"$P/Contents/MacOS/$E\" ]; then "
           "A=$(/usr/bin/file -b \"$P/Contents/MacOS/$E\" 2>/dev/null); "
           "case \"$A\" in *Mach-O*) case \"$A\" in *x86_64*) ;; *) echo \"WSM_ARM64_ONLY $A\"; exit " +
           std::to_string(kLaunchArm64Only) + ";; esac;; esac; "
           "fi; " +
           gui_open_command(bundle_path) + " || { " + lsregister + " -f \"$P\" >/dev/null 2>&1; " +
           gui_open_command(bundle_path) + "; } )";
}

// Exit 0 while the app's own executable runs; otherwise 1, after printing "CRASH <file>" for
// its newest crash report when macOS wrote one.
inline std::string app_running_command(const std::string& bundle_path) {
    const std::string q = guest_shell_quote(bundle_path);
    return "( P=" + q + "; /bin/ps -axo comm= | /usr/bin/grep -qF -- \"$P/Contents/MacOS/\" && exit 0; "
           "E=$(/usr/bin/defaults read \"$P/Contents/Info\" CFBundleExecutable 2>/dev/null); "
           "[ -n \"$E\" ] && R=$(/bin/ls -t \"$HOME/Library/Logs/DiagnosticReports\" 2>/dev/null | "
           "/usr/bin/grep -F -- \"$E\" | /usr/bin/head -n 1) && [ -n \"$R\" ] && echo \"CRASH $R\"; exit 1 )";
}

inline bool launch_output_has(const std::string& out, const char* needle) {
    return out.find(needle) != std::string::npos;
}

// Errors that retrying cannot fix: report them instead of waiting on a window.
inline bool launch_failure_permanent(int rc, const std::string& out) {
    return rc == kLaunchArm64Only || launch_output_has(out, "WSM_ARM64_ONLY") ||
           launch_output_has(out, "-10814") || launch_output_has(out, "Unable to find application") ||
           launch_output_has(out, "-10669") || launch_output_has(out, "-10665") ||
           launch_output_has(out, "-10661") || launch_output_has(out, "-10827") ||
           launch_output_has(out, "-10810") || launch_output_has(out, "damaged") ||
           launch_output_has(out, "does not exist");
}

// A sentence the user can act on, from `open`'s exit status and output.
inline std::string launch_failure_message(const std::string& app_name, int rc, const std::string& out) {
    const std::string name = app_name.empty() ? std::string("This app") : app_name;
    if (rc == kLaunchArm64Only || launch_output_has(out, "WSM_ARM64_ONLY"))
        return name + " is built only for Apple silicon Macs. WSM runs macOS on your PC's Intel or AMD "
               "processor, so this version can't start. Download the Intel or Universal version of " + name +
               " and install that instead.";
    if (launch_output_has(out, "-10814") || launch_output_has(out, "Unable to find application") ||
        launch_output_has(out, "does not exist"))
        return name + " isn't installed in macOS anymore. Remove it from WSM and install it again.";
    if (launch_output_has(out, "-10669") || launch_output_has(out, "-10665") || launch_output_has(out, "-10661"))
        return "macOS says " + name + " can't run on this Mac. It may need a newer macOS version or an Apple silicon Mac.";
    if (launch_output_has(out, "-10827") || launch_output_has(out, "-10810") || launch_output_has(out, "damaged"))
        return name + " couldn't start: its program is missing or damaged. Remove it from WSM and install it again.";
    std::string detail = out;
    if (auto nl = detail.find('\n'); nl != std::string::npos) detail.resize(nl);
    while (!detail.empty() && (detail.back() == '\r' || detail.back() == ' ')) detail.pop_back();
    if (detail.size() > 200) detail = detail.substr(0, 200) + "...";
    return detail.empty() ? name + " couldn't be opened (exit " + std::to_string(rc) + ")."
                          : name + " couldn't be opened: " + detail;
}

// Architecture token reported by wsm-install.sh from `file -b` of the main executable.
inline const char* arch_token_from_file_description(const std::string& description) {
    const bool x64 = description.find("x86_64") != std::string::npos;
    const bool arm = description.find("arm64") != std::string::npos;
    if (x64 && arm) return "universal";
    if (x64) return "x86_64";
    if (arm) return "arm64";
    return "unknown";
}

// Desktop mode: the whole macOS screen in one Windows window. Per-app mode keeps the Dock
// hidden and the desktop empty so neither leaks into cropped app windows; desktop mode brings
// both back, with a real wallpaper. The flag file tells the window reporter not to put WSM's
// flat backdrop back while desktop mode is on.
inline const char* desktop_mode_flag_path() { return "$HOME/Library/Application Support/WSM/desktop-mode"; }

inline std::string desktop_mode_guest_command(bool on) {
    const std::string flag = std::string("\"") + desktop_mode_flag_path() + "\"";
    // Dock and Finder restart only when a setting really changes: this runs again after every
    // reconnect, and restarting Finder closes its windows.
    const std::string dock = on ? "0" : "1", desktop = on ? "1" : "0";
    std::string cmd = on ? "mkdir -p \"$HOME/Library/Application Support/WSM\"; touch " + flag + "; "
                         : "rm -f " + flag + "; ";
    cmd += "[ \"$(defaults read com.apple.dock autohide 2>/dev/null)\" = " + dock +
           " ] && [ \"$(defaults read com.apple.dock autohide-delay 2>/dev/null)\" = " + (on ? "0" : "86400") + " ] || { "
           "defaults write com.apple.dock autohide -bool " + (on ? "false" : "true") + "; "
           "defaults write com.apple.dock autohide-delay -float " + (on ? "0" : "86400") + "; "
           "killall Dock 2>/dev/null; }; ";
    cmd += "[ \"$(defaults read com.apple.finder CreateDesktop 2>/dev/null)\" = " + desktop + " ] || { "
           "defaults write com.apple.finder CreateDesktop -bool " + (on ? "true" : "false") + "; "
           "killall Finder 2>/dev/null; }; ";
    if (on) {
        // A real macOS wallpaper instead of WSM's flat backdrop.
        cmd += "osascript -l JavaScript -e 'ObjC.import(\"AppKit\"); "
               "var d = \"/System/Library/Desktop Pictures\", fm = $.NSFileManager.defaultManager; "
               "var l = ObjC.deepUnwrap(fm.contentsOfDirectoryAtPathError(d, null)) || [], p = null; "
               "l.sort(); for (var i = 0; i < l.length && !p; i++) if (/\\.(heic|jpg|jpeg|png)$/i.test(l[i])) p = d + \"/\" + l[i]; "
               "if (p) { var ws = $.NSWorkspace.sharedWorkspace, s = $.NSScreen.screens; "
               "for (var j = 0; j < s.count; j++) ws.setDesktopImageURLForScreenOptionsError($.NSURL.fileURLWithPath(p), s.objectAtIndex(j), $(), null); }' "
               ">/dev/null 2>&1; true";
    } else {
        cmd += "osascript -l JavaScript -e 'ObjC.import(\"AppKit\"); "
               "var p = $.NSHomeDirectory().js + \"/Library/Application Support/WSM/backdrop.png\"; "
               "if ($.NSFileManager.defaultManager.fileExistsAtPath(p)) { var ws = $.NSWorkspace.sharedWorkspace, s = $.NSScreen.screens; "
               "for (var j = 0; j < s.count; j++) ws.setDesktopImageURLForScreenOptionsError($.NSURL.fileURLWithPath(p), s.objectAtIndex(j), $(), null); }' "
               ">/dev/null 2>&1; true";
    }
    return cmd;
}

// After a restart of WSM: a runtime left in desktop mode goes back to per-app mode.
inline std::string desktop_mode_cleanup_command() {
    return std::string("[ -e \"") + desktop_mode_flag_path() + "\" ] && { " + desktop_mode_guest_command(false) + "; }; true";
}

inline std::string recover_runtime_account_command(uint32_t pid) {
    const auto p = std::to_string(pid);
    const std::string identity = "[ \"$(ps -p " + p + " -o comm=)\" = /System/Library/CoreServices/UserAccountUpdater ]";
    // Same bounded recovery used by provisioning, also needed on later boots.
    // Validate the live executable, and record one attempt per process per boot.
    return identity + " || exit 1; M=/private/var/run/wsm-uau-" + p + ".recovered; "
           "[ ! -e \"$M\" ] || exit 0; sudo -n touch \"$M\" || exit 1; "
           "sudo -n pkill -TERM -x IndexSettings 2>/dev/null; "
           "sudo -n pkill -TERM -x languageassetd 2>/dev/null; "
           "sudo -n kill -TERM " + p + "; sleep 2; " + identity + " && sudo -n kill -KILL " + p + "; true";
}
}
