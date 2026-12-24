// CustomMyKeymint 1.4.6（ITxiao6666/CustomMyKeymint，上游 qwq233/OhMyKeymint）
// 的 SKRootPro (SKP) 适配加载器，带完整 WebUI 能力。
//
// 原模块是 Magisk/KSU 结构（post-fs-data.sh + service.sh + daemon 监督器 +
// keymint/inject ELF + webroot 前端）。SKP 没有 Magisk 的模块目录与脚本阶段，
// 也没有 Zygisk / KSU 的 window.ksu 桥，所以：
//   1) 安装回调把随包的 payload/ 装到 /data/adb/modules/oh_my_keymint，
//      修正权限并（尽力）打 system_file SELinux 标签；
//   2) 主入口在 zygote64 之前 fork，子进程安装 avc_denied 放行 Hook 与
//      filldir64/filldir 进程隐藏 Hook，再依次执行 post-fs-data.sh、service.sh
//      （service.sh 里 daemon 写 /proc/self/attr/current 切 keystore 域后启动）；
//   3) WebUI 由 SDK 的 civetweb 提供：静态页取 webroot/，模块内 OmkWebUI
//      注入 token / 保存的设置，并把前端的 window.ksu 桥（exec/spawn/
//      getPackagesInfo）1:1 映射到 /api/exec、/api/packages 几个接口，
//      前端的 `--webui-*` 命令直接执行 payload 里的 keymint/inject。
//   4) 卸载时停止本模块进程、卸载 Hook 并清理安装树与共享状态。
//
// 边界：
//  - SKRoot 不加载 sepolicy.rule；关键允许项由 avc_denied Hook（comm 前缀
//    keym / inje / sh / keys）放行。
//  - SKRoot 没有 Zygisk：上游依赖 Zygisk Next 的应用侧功能（PIF 指纹、
//    StrongBox 掩码等）在此不可用（前端的命令仍能发出去，由 payload 自行报错）。
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <cstdarg>
#include <string>
#include <vector>
#include <algorithm>
#include <filesystem>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <ctime>
#include <unistd.h>

#include "kernel_module_kit_umbrella.h"

static uint32_t g_comm_off = 0;   // task_struct.comm 偏移，avc hook 解析后共享

namespace fs = std::filesystem;

namespace {

const char* kTag = "omk_skp";
const char* kInstallDir = "/data/adb/modules/oh_my_keymint";
const char* kStateDir = "/data/adb/omk";
const char* kOwnerMarker = ".omk_skp_owner";

bool exists(const std::string& p) {
    std::error_code ec;
    return fs::exists(p, ec);
}

// 上游约定的可执行文件（其余 0644）
bool is_exec_rel(const std::string& rel) {
    static const char* kExec[] = {
        "post-fs-data.sh", "service.sh", "uninstall.sh",
        "daemon", "daemon-injector",
        "bin/resetprop",
        "libs/arm64-v8a/keymint", "libs/arm64-v8a/inject",
        "libs/arm64-v8a/libomk_engineer.so",
        "libs/x86_64/keymint", "libs/x86_64/inject",
    };
    for (const char* e : kExec) if (rel == e) return true;
    if (rel.size() > 4 && rel.compare(rel.size() - 3, 3, ".so") == 0) return true;  // zygisk/*.so
    return false;
}

// 目标目录已存在时，判断它是否就是一个 OMK 安装（包括其他 SKP 移植版）
bool existing_is_omk() {
    std::string prop = std::string(kInstallDir) + "/module.prop";
    FILE* f = fopen(prop.c_str(), "re");
    if (!f) return false;
    char buf[512] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    bool ok = (n > 0) && strstr(buf, "id=oh_my_keymint") != nullptr;
    if (!ok) {
        // 部分 SKP 移植版把 module.prop 换成了自己的名字，再看关键二进制
        struct stat st;
        ok = stat((std::string(kInstallDir) + "/libs/arm64-v8a/keymint").c_str(), &st) == 0;
    }
    return ok;
}

bool marker_ok() {
    std::string p = std::string(kInstallDir) + "/" + kOwnerMarker;
    FILE* f = fopen(p.c_str(), "re");
    if (!f) return false;
    char buf[128] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    return n > 0 && strstr(buf, "omk_skp") != nullptr;
}

// 递归复制 payload -> 安装目录；同时修正权限与（尽力）SELinux 标签
bool install_payload(const std::string& payload, std::string& err) {
    std::error_code ec;
    fs::create_directories(kInstallDir, ec);
    if (ec) { err = "create " + std::string(kInstallDir) + ": " + ec.message(); return false; }

    for (auto it = fs::recursive_directory_iterator(payload, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) { err = "walk: " + ec.message(); return false; }
        const fs::path& src = it->path();
        std::string rel = fs::relative(src, payload, ec).generic_string();
        if (ec) { err = "relative: " + ec.message(); return false; }
        fs::path dst = fs::path(kInstallDir) / rel;

        if (it->is_directory(ec)) {
            fs::create_directories(dst, ec);
            if (ec) { err = "mkdir " + rel + ": " + ec.message(); return false; }
            ::chmod(dst.c_str(), 0755);
            continue;
        }
        if (!it->is_regular_file(ec)) continue;  // 跳过符号链接/设备

        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) { err = "copy " + rel + ": " + ec.message(); return false; }
        ::chmod(dst.c_str(), is_exec_rel(rel) ? 0755 : 0644);
        // 尽力打 system_file 标签（失败不阻断，脚本/二进制可能仍可执行）
        const char label[] = "u:object_r:system_file:s0";
        ::setxattr(dst.c_str(), "security.selinux", label, sizeof(label) - 1, 0);
    }

    std::string marker = std::string(kInstallDir) + "/" + kOwnerMarker;
    FILE* f = fopen(marker.c_str(), "w");
    if (!f) { err = std::string("write marker: ") + strerror(errno); return false; }
    fputs("{\"schema\":1,\"owner\":\"omk_skp\"}\n", f);
    fclose(f);
    ::chmod(marker.c_str(), 0644);
    return true;
}

// 安装后处理：状态目录 + omkdata 软链（安装回调与开机自愈共用）。
void ensure_runtime_state() {
    ::mkdir(kStateDir, 0755);
    ::unlink("/data/adb/omk/restart.keymint");
    ::unlink("/data/adb/omk/restart.injector");
    ::unlink("/data/adb/omk/restart.all");
    ::unlink("/data/adb/omk/keymint");
    ::unlink("/data/adb/omk/inject");
    ::unlink("/data/adb/omk/injector");
    if (!exists(std::string(kStateDir) + "/omkdata"))
        ::symlink("/data/misc/keystore/omk", "/data/adb/omk/omkdata");
}

bool cmdline_has(pid_t pid, const std::string& needle) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[1024];
    ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    ::close(fd);
    if (n <= 0) return false;
    buf[n] = 0;
    for (ssize_t i = 0; i + 1 < n; ++i) if (buf[i] == 0) buf[i] = ' ';
    return strstr(buf, needle.c_str()) != nullptr;
}

void kill_module_processes() {
    DIR* d = ::opendir("/proc");
    if (!d) return;
    struct dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        pid_t pid = (pid_t)atoi(e->d_name);
        if (pid <= 1 || pid == getpid()) continue;
        // 只杀本模块安装树里的进程，避免误伤厂商 keymint HAL
        std::string comm;
        {
            char cpath[64];
            snprintf(cpath, sizeof(cpath), "/proc/%d/comm", pid);
            FILE* cf = fopen(cpath, "re");
            if (cf) {
                char cb[64] = {0};
                if (fgets(cb, sizeof(cb), cf)) comm = cb;
                fclose(cf);
            }
            while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();
        }
        if (comm == "keymint-hide" || cmdline_has(pid, kInstallDir) ||
            cmdline_has(pid, "/data/adb/omk/keymint") ||
            (cmdline_has(pid, "daemon-injector") && cmdline_has(pid, "oh_my_keymint")))
            ::kill(pid, SIGKILL);
    }
    ::closedir(d);
}

}  // namespace

// ---------------------------------------------------------------------------
// SELinux：SKRoot 不加载 sepolicy.rule，OMK 的 keymint/inject 需要 keystore /
// hal_keymint 等允许项。这里用 SDK 提供的 avc_denied 可 Hook 点做“按进程放行”：
// 仅当 current->comm 属于 OMK 自己的进程（keymint/inject/r1-helper）时，
// 把 avc_denied 的返回改成 0（放行），等同给这些进程一个 permissive 域，
// 不改变全局 enforcing，也不影响其它进程。
// ---------------------------------------------------------------------------
namespace {

kernel_module::HookHandle g_avc_hook = nullptr;

void log_line(const char* fmt, ...) {
    FILE* f = fopen("/data/adb/omk/skroot-avc.log", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

bool install_selinux_allow_hook() {
    using namespace asmjit;
    using namespace asmjit::a64;
    using namespace asmjit::a64::Predicate;

    uint32_t comm_off = 0;
    KModErr e = kernel_module::btf_resolve_member_offset("task_struct", "comm", comm_off);
    if (is_failed(e)) { log_line("btf task_struct.comm failed: %s", to_string(e).c_str()); return false; }
    g_comm_off = comm_off;

    uint64_t entry = 0, ret_before = 0;
    uint32_t arg_size = 0;
    e = kernel_module::get_avc_denied_kaddr(entry, ret_before, arg_size);
    if (is_failed(e)) { log_line("get_avc_denied_kaddr failed: %s", to_string(e).c_str()); return false; }

    aarch64_asm_ctx ctx = init_aarch64_asm();
    auto a = ctx.assembler();
    Label done = a->newLabel();

    kernel_module::arm64_before_hook_start(a);
    kernel_module::export_symbol::get_current(a, x9);
    a->ldr(w10, ptr(x9, comm_off));

    // 每个候选前缀：命中则放行，否则继续比较
    const uint32_t prefixes[] = {
        0x6d79656bu,  // "keym"  -> keymint
        0x656a6e69u,  // "inje"  -> inject
        0x00006873u,  // "sh"    -> WebUI/脚本（daemon 监督、--webui-* 包装）
        0x7379656bu,  // "keys"  -> keystore / keystore2
        0x2d637072u,  // "rpc-"  -> rsbinder RPC 工作线程（comm "rpc-conn"）
    };
    for (uint32_t v : prefixes) {
        Label skip = a->newLabel();
        aarch64_asm_mov_w(a, w11, v);
        a->cmp(w10, w11);
        a->b(CondCode::kNE, skip);
        a->mov(x0, 0);          // 放行
        a->b(done);
        a->bind(skip);
    }
    a->bind(done);
    kernel_module::arm64_before_hook_end(a, true);

    e = kernel_module::install_kernel_function_before_hook(ret_before, aarch64_asm_to_bytes(a), &g_avc_hook);
    if (is_failed(e)) { log_line("install avc hook failed: %s", to_string(e).c_str()); return false; }
    log_line("avc bypass installed: comm_off=%u entry=0x%llx ret_before=0x%llx arg=%u",
             comm_off, (unsigned long long)entry, (unsigned long long)ret_before, arg_size);
    return true;
}

}  // namespace


// ---------------------------------------------------------------------------
// 进程隐藏：Hook filldir64，在 /proc 枚举时跳过“已隐藏 pid”的目录项。
// pid 列表由本进程的守护线程周期性扫描 /proc 得到，写入内核共享缓冲。
// 目标：本模块（oh_my_keymint / keymint / daemon / daemon-injector / r1-helper /
// webui_loader）与“设备标识管理”模块（deviceIdentityManagerSKP*）的全部进程。
// ---------------------------------------------------------------------------
namespace {

const int kMaxHidden = 256;
uint64_t g_hide_kaddr = 0;
kernel_module::HookHandle g_hide_hook = nullptr;
kernel_module::HookHandle g_hide_hook32 = nullptr;

std::string slurp(const std::string& path) {
    FILE* f = fopen(path.c_str(), "re");
    if (!f) return {};
    std::string out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return out;
}

bool hidden_by_rules(pid_t pid) {
    std::string cmd = slurp("/proc/" + std::to_string(pid) + "/cmdline");
    for (char& c : cmd) if (c == '\0') c = ' ';
    std::string comm = slurp("/proc/" + std::to_string(pid) + "/comm");
    while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();

    char cwd[512] = {0};
    std::string cwd_link = "/proc/" + std::to_string(pid) + "/cwd";
    ssize_t cl = readlink(cwd_link.c_str(), cwd, sizeof(cwd) - 1);
    std::string cwd_s = cl > 0 ? std::string(cwd, (size_t)cl) : std::string();

    static const char* kCmdMarkers[] = {
        "oh_my_keymint",
        "deviceIdentityManagerSKP",
    };
    for (const char* m : kCmdMarkers) {
        if (cmd.find(m) != std::string::npos) return true;
        if (!cwd_s.empty() && cwd_s.find(m) != std::string::npos) return true;
    }

    static const char* kCommPrefix[] = {
        "keymint", "inject", "daemon-injector",
    };
    for (const char* m : kCommPrefix)
        if (comm.rfind(m, 0) == 0) return true;
    return false;
}

void refresh_hidden_list(pid_t self) {
    if (!g_hide_kaddr) return;
    uint8_t buf[8 + 8 * kMaxHidden] = {0};
    uint32_t count = 0;
    DIR* d = opendir("/proc");
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d)) != nullptr && count < (uint32_t)kMaxHidden) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        pid_t pid = (pid_t)atoi(e->d_name);
        if (pid <= 1) continue;
        if (!hidden_by_rules(pid)) continue;
        struct stat st;
        char pbuf[32];
        snprintf(pbuf, sizeof(pbuf), "/proc/%d", pid);
        if (stat(pbuf, &st) != 0) continue;
        uint64_t ino = (uint64_t)st.st_ino;
        memcpy(buf + 8 + 8 * count, &ino, sizeof(ino));
        ++count;
    }
    closedir(d);
    memcpy(buf, &count, sizeof(count));
    KModErr we = kernel_module::write_kernel_mem(g_hide_kaddr, buf, 8 + 8 * count);
    static uint32_t last = 0xffffffffu;
    if (count != last || is_failed(we)) {
        last = count;
        log_line("hide: count=%u write=%s first=%d", count, to_string(we).c_str(),
                 count ? *(pid_t*)(buf + 8) : -1);
    }
}

bool install_hide_one(const char* symbol, bool legacy_int, kernel_module::HookHandle* out) {
    using namespace asmjit;
    using namespace asmjit::a64;
    using namespace asmjit::a64::Predicate;

    uint64_t kaddr = 0;
    KModErr e = kernel_module::kallsyms_lookup_name(symbol, kaddr);
    if (is_failed(e) || !kaddr) {
        log_line("hide: %s not found: %s", symbol, to_string(e).c_str());
        return false;
    }

    aarch64_asm_ctx ctx = init_aarch64_asm();
    auto a = ctx.assembler();
    Label L_hidden = a->newLabel(), L_loop = a->newLabel(), L_done = a->newLabel();

    kernel_module::arm64_before_hook_start(a);
    // 调用者是 sh 脚本或 keymint 自身时不做隐藏，避免 daemon 监督/pidof 误判
    if (g_comm_off) {
        kernel_module::export_symbol::get_current(a, x9);
        a->ldr(w11, ptr(x9, g_comm_off));
        aarch64_asm_mov_w(a, w12, 0x00006873u);   // "sh\0"
        a->cmp(w11, w12);
        a->b(CondCode::kEQ, L_done);
        aarch64_asm_mov_w(a, w12, 0x6d79656bu);   // "keym"
        a->cmp(w11, w12);
        a->b(CondCode::kEQ, L_done);
        aarch64_asm_mov_w(a, w12, 0x6f646970u);   // "pido" (pidof 监督)
        a->cmp(w11, w12);
        a->b(CondCode::kEQ, L_done);
        aarch64_asm_mov_w(a, w12, 0x32714b37u);   // "7Kq2" 本模块 ELF（卸载清理/pkill 需要看见自己）
        a->cmp(w11, w12);
        a->b(CondCode::kEQ, L_done);
    }
    aarch64_asm_mov_x(a, x9, g_hide_kaddr);
    a->ldr(w10, ptr(x9));
    a->cbz(w10, L_done);
    a->add(x12, x9, 8);
    a->bind(L_loop);
    a->ldr(x11, ptr(x12));
    a->cmp(x11, x4);
    a->b(CondCode::kEQ, L_hidden);
    a->add(x12, x12, 8);
    a->sub(w10, w10, 1);
    a->cbnz(w10, L_loop);
    a->b(L_done);
    a->bind(L_hidden);
    if (legacy_int) {
        a->mov(x0, xzr);                       // 老 filldir：0 = 成功
    } else if (kernel_module::is_kernel_version_less("6.1.0")) {
        a->mov(x0, xzr);
    } else {
        a->mov(x0, Imm(1));                    // 6.1+ filldir64：1 = 继续
    }
    kernel_module::arm64_before_hook_end(a, false);
    a->bind(L_done);
    kernel_module::arm64_before_hook_end(a, true);

    e = kernel_module::install_kernel_function_before_hook(kaddr, aarch64_asm_to_bytes(a), out);
    if (is_failed(e)) {
        log_line("hide: hook %s failed: %s", symbol, to_string(e).c_str());
        return false;
    }
    log_line("hide: hook %s at 0x%llx", symbol, (unsigned long long)kaddr);
    return true;
}

bool install_hide_hook() {
    KModErr e = kernel_module::alloc_kernel_mem(8 + 8 * kMaxHidden, g_hide_kaddr);
    if (is_failed(e)) {
        log_line("hide: alloc_kernel_mem failed: %s", to_string(e).c_str());
        return false;
    }
    uint8_t zero[8 + 8 * kMaxHidden] = {0};
    kernel_module::write_kernel_mem(g_hide_kaddr, zero, sizeof(zero));

    // 同时挂 filldir64（getdents64）与 filldir（getdents，部分 ps/toybox 走这条）
    bool ok64 = install_hide_one("filldir64", false, &g_hide_hook);
    bool ok32 = install_hide_one("filldir", true, &g_hide_hook32);
    return ok64 || ok32;
}

}  // namespace

std::string module_on_install(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    std::string base = module_private_dir ? module_private_dir : "";
    if (base.empty()) return "OMK: 私有目录为空";
    std::string payload = base + "/payload";

    const char* required[] = {
        "post-fs-data.sh", "service.sh", "daemon", "daemon-injector",
        "libs/arm64-v8a/keymint", "libs/arm64-v8a/inject",
    };
    for (const char* rel : required) {
        if (!exists(payload + "/" + rel))
            return std::string("OMK 资源不完整，缺少 payload/") + rel;
    }

    if (exists(kInstallDir) && !marker_ok() && !existing_is_omk())
        return std::string("目标目录已存在且不是本 SKP 安装的: ") + kInstallDir;

    kill_module_processes();
    std::error_code ec;
    fs::remove_all(kInstallDir, ec);

    std::string err;
    if (!install_payload(payload, err))
        return "OMK 安装失败: " + err;

    // 对齐原 customize.sh 的安装后处理：清掉重启/hot-update 残留，补 omkdata 链接
    ensure_runtime_state();
    printf("[%s] installed payload -> %s\n", kTag, kInstallDir);
    return "";
}

void module_on_uninstall(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    (void)module_private_dir;
    printf("[%s] uninstall: stopping processes\n", kTag);
    kill_module_processes();
    if (g_avc_hook) { kernel_module::uninstall_kernel_hook(g_avc_hook); g_avc_hook = nullptr; }
    if (g_hide_hook) { kernel_module::uninstall_kernel_hook(g_hide_hook); g_hide_hook = nullptr; }
    if (g_hide_hook32) { kernel_module::uninstall_kernel_hook(g_hide_hook32); g_hide_hook32 = nullptr; }
    if (g_hide_kaddr) {
        uint8_t zero[8 + 8 * kMaxHidden] = {0};
        kernel_module::write_kernel_mem(g_hide_kaddr, zero, sizeof(zero));
        g_hide_kaddr = 0;
    }
    std::error_code ec;
    if (marker_ok() || existing_is_omk() || !exists(kInstallDir)) {
        fs::remove_all(kInstallDir, ec);
    } else {
        printf("[%s] 目标目录非本模块安装，保留: %s\n", kTag, kInstallDir);
    }
    // 与原 uninstall.sh 对齐：清理共享状态（含 keybox/配置）
    ::system("rm -rf /data/adb/omk /data/misc/keystore/omk");
}

int skroot_module_main(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    printf("[%s] start\n", kTag);

    std::string base = module_private_dir ? module_private_dir : "";
    if (!exists(std::string(kInstallDir) + "/post-fs-data.sh")) {
        // 自愈：/data/adb/modules/oh_my_keymint 可能被外部清理（重装其它模块、
        // 清理 /data/adb/modules 等）。模块私有目录里的 payload/ 还在，直接恢复
        // 安装并继续开机流程，避免静默跳过导致模块永久“失效”。
        if (base.empty() || !exists(base + "/payload")) {
            printf("[%s] 未找到已安装模块，且私有 payload 不可用（priv=%s），跳过\n",
                   kTag, base.c_str());
            return 0;
        }
        if (exists(kInstallDir) && !marker_ok() && !existing_is_omk()) {
            printf("[%s] 目标目录已存在且不是 OMK 安装，拒绝自愈: %s\n", kTag, kInstallDir);
            return 0;
        }
        printf("[%s] 未找到已安装模块，从 %s/payload 自愈\n", kTag, base.c_str());
        std::error_code ec;
        fs::remove_all(kInstallDir, ec);
        std::string err;
        if (!install_payload(base + "/payload", err)) {
            printf("[%s] 自愈失败: %s\n", kTag, err.c_str());
            return 0;
        }
        ensure_runtime_state();
        printf("[%s] 自愈完成 -> %s\n", kTag, kInstallDir);
    } else {
        ensure_runtime_state();
    }

    pid_t pid = ::fork();
    if (pid < 0) { printf("[%s] fork failed: %s\n", kTag, strerror(errno)); return 3; }
    if (pid == 0) {
        ::setsid();
        // 在子进程里装 SELinux 放行 Hook（入口保持快速返回；Hook 装在核心里，进程退出不影响）
        if (!install_selinux_allow_hook())
            printf("[%s] SELinux hook 未安装，keymint 可能因 avc denied 退出\n", kTag);
        // 进程隐藏：装 filldir64 Hook，并起一个守护循环刷新 pid 列表
        if (install_hide_hook()) {
            pid_t hide_pid = fork();
            if (hide_pid == 0) {
                setsid();
                // 进程名以 keym 开头，复用 avc 白名单，保证能读其它域的 /proc/<pid>
                prctl(PR_SET_NAME, "keymint-hide", 0, 0, 0);
                while (true) { refresh_hidden_list(getpid()); sleep(2); }
            }
        }
        std::string path = std::string(kInstallDir) + "/bin:/system/bin:/system/xbin:/system_ext/bin";
        setenv("PATH", path.c_str(), 1);
        setenv("HOME", "/data/local/tmp", 1);
        const char* mod = kInstallDir;
        printf("[%s] child runs scripts in %s\n", kTag, mod);
        fflush(stdout);
        // 用绝对路径执行脚本：避免 MODDIR 变成 "." 导致 daemon-injector 的
        // TARGET_INJECTOR（./libs/...）无法匹配 /proc/<pid>/maps 而反复注入。
        execl("/system/bin/sh", "sh", "-c",
              "cd \"$0\" && sh \"$0/post-fs-data.sh\" && sleep 6 && sh \"$0/service.sh\"",
              mod, (char*)nullptr);
        _exit(127);
    }
    printf("[%s] dispatched pid=%d\n", kTag, (int)pid);
    return 0;
}


#include "webui_section.inc"


// ---------------------------------------------------------------------------
// 名片：移植自官方 OhMyKeymint 1.3.0-7742865 (qwq233/OhMyKeymint)
// ---------------------------------------------------------------------------
SKROOT_MODULE_NAME("CustomMyKeymint (SKP)")
SKROOT_MODULE_VERSION("1.4.6-299-8154d0f-skp.3")
SKROOT_MODULE_DESC("CustomMyKeymint 1.4.6 移植为 SKP：安装 payload、拉起 keymint/injector，并提供完整 WebUI")
SKROOT_MODULE_AUTHOR("ITxiao6666/CustomMyKeymint")
SKROOT_MODULE_ID32("7Kq2mW9tYbX4cR8nZaP3sVd6hLf1jUgE")
SKROOT_MODULE_ON_INSTALL(module_on_install)
SKROOT_MODULE_ON_UNINSTALL(module_on_uninstall)
SKROOT_MODULE_WEB_UI(OmkWebUI)
