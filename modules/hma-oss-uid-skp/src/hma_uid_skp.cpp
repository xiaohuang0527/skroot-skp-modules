// HMA-OSS UID SKP — SKRoot Pro port of qiulai22/hma-oss-uid.
//
// Upstream: https://github.com/qiulai22/hma-oss-uid (GPL-3.0-or-later)
//   HMA-OSS UID v1.5-867ba96d: ZygoteLoader-built Zygisk module
//   (zygisk/arm64-v8a.so + classes.dex Java system_server hooks + native UID
//   backend + companion).
//
// This SKP port (2026-12-24):
//   - Packages the upstream Zygisk payload (zygisk/arm64-v8a.so, classes.dex,
//     packages/android, module.prop, manager.apk) as an SKRoot Pro module.
//   - skroot_module_main (runs before zygote64 exists) exposes the module dir
//     at /data/adb/modules/<ID32>/ with module.prop + zygisk + classes*.dex +
//     packages links, which is what NyaZygisk SKP's zygisk loader reads via
//     api->getModuleDir(). (NyaZygisk only links zygisk/config/data/cache; the
//     ZygoteLoader native backend additionally needs classes*.dex and packages/.)
//   - After boot_completed, installs the upstream manager APK for user 0 if
//     org.frknkrc44.hma_oss is not installed yet.
//
// Notes:
//   - Upstream Magisk-specific scripts (customize.sh / action.sh / hmaoss.sh /
//     update_desc.sh / migration) are not used.
//   - The manager APK is also shipped as manager.apk for manual install.
#include "kernel_module_kit_umbrella.h"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static const char* kId32 = "HMAOSSUIDSKP20261224aZ9xK7mP3vR8";
static const char* kExposeDir = "/data/adb/modules/HMAOSSUIDSKP20261224aZ9xK7mP3vR8";
static const char* kManagerPkg = "org.frknkrc44.hma_oss";
static const char* kBootLog = "/data/local/tmp/hma_uid_skp_boot.log";
static const char* kPmLog = "/data/local/tmp/hma_uid_skp_pm.log";

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------

static void boot_log(const std::string& line) {
    int fd = open(kBootLog, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;
    std::string s = line + "\n";
    ssize_t n = write(fd, s.data(), s.size());
    (void)n;
    close(fd);
}

static bool read_file(const std::string& path, std::string& out) {
    out.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

static bool write_file_atomic(const std::string& path, const std::string& data, mode_t mode) {
    std::string tmp = path + ".skp.tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    const char* p = data.data();
    size_t left = data.size();
    while (left > 0) {
        ssize_t n = write(fd, p, left);
        if (n <= 0) { if (errno == EINTR) continue; close(fd); unlink(tmp.c_str()); return false; }
        p += n; left -= (size_t)n;
    }
    fchmod(fd, mode);
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0) { unlink(tmp.c_str()); return false; }
    return true;
}

static int mkdir_p(const std::string& path, mode_t mode) {
    if (path.empty()) return -1;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') { cur = "/"; i = 1; }
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        std::string seg = path.substr(i, j - i);
        i = j + 1;
        if (seg.empty()) continue;
        if (!cur.empty() && cur.back() != '/') cur += '/';
        cur += seg;
        if (mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) return -1;
        if (j == path.size()) break;
    }
    return 0;
}

static bool path_exists(const std::string& p) {
    struct stat st;
    return lstat(p.c_str(), &st) == 0;
}

static bool symlink_force(const std::string& target, const std::string& link) {
    struct stat st;
    if (lstat(link.c_str(), &st) == 0) {
        if (S_ISDIR(st.st_mode)) return false;  // never clobber a real directory
        unlink(link.c_str());
    }
    return symlink(target.c_str(), link.c_str()) == 0;
}

// Put a real (DT_REG) copy of a dex file into the exposed dir: hard link when
// possible (same /data filesystem), otherwise copy. Replaces stale links.
static bool place_dex_file(const std::string& src, const std::string& dst) {
    struct stat st;
    if (lstat(dst.c_str(), &st) == 0) {
        if (S_ISREG(st.st_mode) && st.st_size > 0) return true;
        if (S_ISDIR(st.st_mode)) return false;
        unlink(dst.c_str());
    }
    if (link(src.c_str(), dst.c_str()) == 0) return true;
    std::string data;
    if (!read_file(src, data) || data.empty()) return false;
    return write_file_atomic(dst, data, 0644);
}

static bool capture_cmd(const std::string& cmd, std::string& out) {
    out.clear();
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return false;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    int rc = pclose(f);
    return rc == 0;
}

static std::string read_boot_id() {
    std::string s;
    if (!read_file("/proc/sys/kernel/random/boot_id", s)) return "?";
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

// ---------------------------------------------------------------------------
// expose the upstream Zygisk module to NyaZygisk SKP
// ---------------------------------------------------------------------------

static void setup_expose(const std::string& priv) {
    boot_log("== hma_uid_skp_boot start boot=" + read_boot_id());
    boot_log("   priv=" + priv);

    mkdir_p("/data/adb/modules", 0755);
    int rc = mkdir_p(kExposeDir, 0755);
    chmod(kExposeDir, 0755);
    boot_log("   expose mkdir rc=" + std::to_string(rc));

    // module.prop for the exposed (/data/adb/modules) copy
    std::string prop;
    if (read_file(priv + "module.prop", prop) && !prop.empty()) {
        write_file_atomic(std::string(kExposeDir) + "/module.prop", prop, 0644);
    }

    // zygisk/ -> upstream Zygisk API v4 module (zygisk_module_entry + companion)
    bool z_ok = symlink_force(priv + "zygisk", std::string(kExposeDir) + "/zygisk");

    // ZygoteLoader's native backend does openat(api->getModuleDir(), ...):
    //   "packages/<pkg>" (scope gate: packages/android) and classes*.dex
    // NOTE: open_files() in the upstream backend only accepts dirent entries with
    // d_type == DT_REG, so classes*.dex MUST be a real file in the exposed dir.
    // A symlink (DT_LNK) gets skipped -> dex_count 0 -> InMemoryDexClassLoader([])
    // -> ART abort "Check failed: !error_msgs.empty()" in system_server.
    // Hard-link the dex file (same /data fs) or copy it as a fallback.
    int dex_count = 0;
    DIR* d = opendir(priv.c_str());
    if (d) {
        struct dirent* e;
        while ((e = readdir(d))) {
            const char* n = e->d_name;
            if (strncmp(n, "classes", 7) != 0 || strstr(n, ".dex") == nullptr) continue;
            if (place_dex_file(priv + n, std::string(kExposeDir) + "/" + n)) dex_count++;
        }
        closedir(d);
    }
    bool p_ok = symlink_force(priv + "packages", std::string(kExposeDir) + "/packages");
    boot_log(std::string("   expose zygisk=") + (z_ok ? "1" : "0") + " dex=" + std::to_string(dex_count) +
             " packages=" + (p_ok ? "1" : "0"));

    // SELinux: zygote reads the real module dir through the links; label it the
    // same way NyaZygisk SKP labels every exposed module (system_file).
    std::string pdir = priv;
    if (!pdir.empty() && pdir.back() == '/') pdir.pop_back();
    std::string cmd = "chcon -R u:object_r:system_file:s0 '" + std::string(kExposeDir) + "' '" + pdir +
                      "' >/dev/null 2>&1";
    int crc = system(cmd.c_str());
    boot_log("   expose chcon rc=" + std::to_string(crc));

    // Check what zygote will actually see against the exposed dir.
    boot_log(std::string("   expose check module.prop=") +
             (path_exists(std::string(kExposeDir) + "/module.prop") ? "1" : "0") +
             " zygisk/arm64-v8a.so=" +
             (path_exists(std::string(kExposeDir) + "/zygisk/arm64-v8a.so") ? "1" : "0") +
             " classes.dex=" +
             (path_exists(std::string(kExposeDir) + "/classes.dex") ? "1" : "0") +
             " packages/android=" +
             (path_exists(std::string(kExposeDir) + "/packages/android") ? "1" : "0"));
}

// ---------------------------------------------------------------------------
// manager APK install (mirrors upstream customize.d/35-install-manager-app.sh)
// ---------------------------------------------------------------------------

static bool wait_boot_completed(int max_tries) {
    for (int i = 0; i < max_tries; i++) {
        char v[PROP_VALUE_MAX] = {0};
        if (__system_property_get("sys.boot_completed", v) > 0 && strcmp(v, "1") == 0) return true;
        usleep(100000);
    }
    return false;
}

static void maybe_install_manager(const std::string& priv) {
    std::string apk = priv + "manager.apk";
    if (!path_exists(apk)) { boot_log("   manager: apk missing"); return; }
    if (!wait_boot_completed(1800)) { boot_log("   manager: boot_completed timeout"); return; }

    std::string out;
    capture_cmd("/system/bin/pm path " + std::string(kManagerPkg) + " 2>/dev/null", out);
    if (out.find("package:") != std::string::npos) {
        boot_log("   manager: already installed");
        return;
    }

    std::string cmd = "/system/bin/pm install -r --user 0 '" + apk + "' >" + kPmLog + " 2>&1";
    int rc = system(cmd.c_str());
    boot_log("   manager: pm install rc=" + std::to_string(rc));

    std::string pm;
    if (read_file(kPmLog, pm) && !pm.empty()) {
        // keep the first line only (usually Success / Failure [reason])
        size_t nl = pm.find('\n');
        if (nl != std::string::npos) pm.resize(nl);
        boot_log("   manager: pm says: " + pm);
    }
}

// ---------------------------------------------------------------------------
// SKRoot module entry + callbacks
// ---------------------------------------------------------------------------

int skroot_module_main(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    if (!module_private_dir) return 0;
    std::string priv(module_private_dir);
    if (priv.empty() || priv.back() != '/') priv += '/';

    // SKRoot calls this before zygote64 exists; do everything in a detached
    // child so the entry returns immediately.
    pid_t pid = fork();
    if (pid != 0) return 0;
    setsid();
    int dn = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (dn >= 0) {
        dup2(dn, 0);
        dup2(dn, 1);
        if (dn > 2) close(dn);
    }

    setup_expose(priv);
    maybe_install_manager(priv);
    _exit(0);
}

std::string module_on_install(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    (void)module_private_dir;
    return "";
}

void module_on_uninstall(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    (void)module_private_dir;
    // Remove the zygisk expose dir; the SKRoot module dir itself is removed by
    // the installer. Manager app + its settings are left for the user.
    std::string cmd = "rm -rf '" + std::string(kExposeDir) + "'";
    (void)system(cmd.c_str());
}

SKROOT_MODULE_NAME("HMA-OSS UID (SKP)")
SKROOT_MODULE_VERSION("v1.5-867ba96d-skp1")
SKROOT_MODULE_DESC("HMA-OSS UID v1.5 (qiulai22/hma-oss-uid) for SKRoot Pro — Zygisk via NyaZygisk SKP")
SKROOT_MODULE_AUTHOR("frknkrc44 & Moderate-Qi & qiulai22 (upstream) / SKP port")
SKROOT_MODULE_ID32("HMAOSSUIDSKP20261224aZ9xK7mP3vR8")
SKROOT_MODULE_ON_INSTALL(module_on_install)
SKROOT_MODULE_ON_UNINSTALL(module_on_uninstall)
