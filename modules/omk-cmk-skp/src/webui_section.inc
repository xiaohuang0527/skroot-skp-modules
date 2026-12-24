// ---------------------------------------------------------------------------
// WebUI（SKP）：CustomMyKeymint 1.4.6 前端所需的 ksu 桥与本地接口
//   GET  /                        → webroot/index.html（注入 token / 已保存设置）
//   GET  /omk-ksu-shim.js         → window.ksu 桥（exec / spawn / getPackagesInfo）
//   GET  /module_dir.txt          → 模块私有目录
//   GET  /api/packages            → 应用列表（pm list packages）
//   GET  /api/settings            → WebUI 设置（语言 / 外观）
//   POST /api/exec                → {cmd,args} → {errno,stdout,stderr}
//   POST /api/settings            → 保存 WebUI 设置
//   GET  /internal/{insets,colors}.css
// ---------------------------------------------------------------------------
#include <poll.h>

#ifndef OMK_SHELL_PATH
#define OMK_SHELL_PATH "/system/bin/sh"
#endif

namespace {

std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out += (char)c;
        }
    }
    return out;
}

// 嵌到 <script> 里的 JSON：避免提前閉合标签
std::string json_for_script(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        if (c == '<') out += "\\u003c";
        else if (c == '>') out += "\\u003e";
        else out.push_back(c);
    }
    return out;
}

std::string read_file_str(const std::string& path, size_t max_size = 512 * 1024) {
    FILE* f = fopen(path.c_str(), "re");
    if (!f) return {};
    std::string out;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
        if (out.size() >= max_size) break;
    }
    fclose(f);
    return out;
}

bool write_file_atomic(const std::string& path, const std::string& data, mode_t mode) {
    std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "w");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    if (fclose(f) != 0) ok = false;
    if (!ok) { ::unlink(tmp.c_str()); return false; }
    ::chmod(tmp.c_str(), mode);
    if (::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
    return true;
}

bool path_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

void replace_all_str(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

std::string shell_quote_arg(const std::string& a) {
    std::string out;
    out.reserve(a.size() + 2);
    out.push_back('\'');
    for (char c : a) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

// 执行一条 shell 命令，分开收集 stdout/stderr，带超时（毫秒）。
// 返回：子进程退出码（被信号杀为 128+sig），超时返回 124，fork/pipe 失败返回 -1。
int run_capture(const std::string& cmd, std::string& out, std::string& err, int timeout_ms) {
    out.clear();
    err.clear();
    int op[2] = {-1, -1}, ep[2] = {-1, -1};
    if (::pipe(op) != 0) return -1;
    if (::pipe(ep) != 0) { ::close(op[0]); ::close(op[1]); return -1; }
    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(op[0]); ::close(op[1]); ::close(ep[0]); ::close(ep[1]);
        return -1;
    }
    if (pid == 0) {
        ::setsid();
        int dev = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (dev >= 0) { ::dup2(dev, 0); ::close(dev); }
        ::dup2(op[1], 1);
        ::dup2(ep[1], 2);
        ::close(op[0]); ::close(op[1]); ::close(ep[0]); ::close(ep[1]);
        ::execl(OMK_SHELL_PATH, "sh", "-c", cmd.c_str(), (char*)nullptr);
        ::_exit(127);
    }
    ::close(op[1]);
    ::close(ep[1]);
    ::fcntl(op[0], F_SETFL, O_NONBLOCK);
    ::fcntl(ep[0], F_SETFL, O_NONBLOCK);

    const size_t kMaxOut = 8 * 1024 * 1024;
    const size_t kMaxErr = 256 * 1024;
    bool o_open = true, e_open = true, exited = false, timed_out = false;
    int status = 0;
    struct timespec ts0;
    ::clock_gettime(CLOCK_MONOTONIC, &ts0);

    auto elapsed_ms = [&]() -> long long {
        struct timespec ts;
        ::clock_gettime(CLOCK_MONOTONIC, &ts);
        return (long long)(ts.tv_sec - ts0.tv_sec) * 1000 + (ts.tv_nsec - ts0.tv_nsec) / 1000000;
    };

    char buf[8192];
    while (true) {
        struct pollfd pfds[2];
        int n = 0;
        if (o_open) { pfds[n].fd = op[0]; pfds[n].events = POLLIN; pfds[n].revents = 0; ++n; }
        if (e_open) { pfds[n].fd = ep[0]; pfds[n].events = POLLIN; pfds[n].revents = 0; ++n; }
        if (n > 0) {
            int pr = ::poll(pfds, n, exited ? 20 : 50);
            if (pr > 0) {
                for (int i = 0; i < n; ++i) {
                    if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
                    bool is_out = (pfds[i].fd == op[0]);
                    while (true) {
                        ssize_t r = ::read(pfds[i].fd, buf, sizeof(buf));
                        if (r > 0) {
                            std::string& dst = is_out ? out : err;
                            size_t cap = is_out ? kMaxOut : kMaxErr;
                            if (dst.size() < cap)
                                dst.append(buf, std::min((size_t)r, cap - dst.size()));
                            if (r < (ssize_t)sizeof(buf)) break;
                        } else if (r == 0) {
                            if (is_out) { ::close(op[0]); op[0] = -1; o_open = false; }
                            else { ::close(ep[0]); ep[0] = -1; e_open = false; }
                            break;
                        } else {
                            if (errno == EINTR) continue;
                            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                            if (is_out) { ::close(op[0]); op[0] = -1; o_open = false; }
                            else { ::close(ep[0]); ep[0] = -1; e_open = false; }
                            break;
                        }
                    }
                }
            }
        }
        if (!exited) {
            pid_t w = ::waitpid(pid, &status, WNOHANG);
            if (w == pid) exited = true;
        }
        long long now = elapsed_ms();
        if (!exited && now > (long long)timeout_ms) {
            timed_out = true;
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            exited = true;
        }
        if (exited && !o_open && !e_open) break;
        // 子进程已退出，但孙进程还拿着管道：再读一会儿就放弃
        if (exited && now > (long long)timeout_ms + 2000) break;
    }
    if (op[0] >= 0) ::close(op[0]);
    if (ep[0] >= 0) ::close(ep[0]);
    if (timed_out) return 124;
    if (!exited) return 125;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

// ---- 极简 JSON 解析（只为本模块自己的 shim 请求服务） ----

void skip_ws(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
}

bool parse_json_str(const std::string& s, size_t& i, std::string& out) {
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i++];
        if (c == '"') return true;
        if (c != '\\') { out.push_back((char)c); continue; }
        if (i >= s.size()) return false;
        char e = s[i++];
        switch (e) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                if (i + 4 > s.size()) return false;
                unsigned v = 0;
                for (int k = 0; k < 4; ++k) {
                    char h = s[i + k];
                    v <<= 4;
                    if (h >= '0' && h <= '9') v |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') v |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v |= (unsigned)(h - 'A' + 10);
                    else return false;
                }
                i += 4;
                if (v < 0x80) out.push_back((char)v);
                else if (v < 0x800) {
                    out.push_back((char)(0xC0 | (v >> 6)));
                    out.push_back((char)(0x80 | (v & 0x3F)));
                } else {
                    out.push_back((char)(0xE0 | (v >> 12)));
                    out.push_back((char)(0x80 | ((v >> 6) & 0x3F)));
                    out.push_back((char)(0x80 | (v & 0x3F)));
                }
                break;
            }
            default: return false;
        }
    }
    return false;
}

// 跳过不认识的字段值
bool skip_json_value(const std::string& s, size_t& i, int depth = 0) {
    if (depth > 16) return false;
    skip_ws(s, i);
    if (i >= s.size()) return false;
    char c = s[i];
    if (c == '"') { std::string tmp; return parse_json_str(s, i, tmp); }
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        ++i;
        while (true) {
            skip_ws(s, i);
            if (i < s.size() && s[i] == close) { ++i; return true; }
            if (c == '{') {
                std::string key;
                if (!parse_json_str(s, i, key)) return false;
                skip_ws(s, i);
                if (i >= s.size() || s[i] != ':') return false;
                ++i;
            }
            if (!skip_json_value(s, i, depth + 1)) return false;
            skip_ws(s, i);
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (i < s.size() && s[i] == close) { ++i; return true; }
            return false;
        }
    }
    // number / true / false / null
    size_t start = i;
    while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.')) ++i;
    return i > start;
}

bool parse_exec_body(const std::string& body, std::string& cmd, std::vector<std::string>& args) {
    args.clear();
    cmd.clear();
    size_t i = 0;
    skip_ws(body, i);
    if (i >= body.size() || body[i] != '{') return false;
    ++i;
    bool have_cmd = false;
    while (true) {
        skip_ws(body, i);
        if (i < body.size() && body[i] == '}') break;
        std::string key;
        if (!parse_json_str(body, i, key)) return false;
        skip_ws(body, i);
        if (i >= body.size() || body[i] != ':') return false;
        ++i;
        skip_ws(body, i);
        if (key == "cmd") {
            if (!parse_json_str(body, i, cmd)) return false;
            have_cmd = true;
        } else if (key == "args") {
            if (i >= body.size() || body[i] != '[') return false;
            ++i;
            while (true) {
                skip_ws(body, i);
                if (i < body.size() && body[i] == ']') { ++i; break; }
                std::string a;
                if (!parse_json_str(body, i, a)) return false;
                args.push_back(a);
                skip_ws(body, i);
                if (i < body.size() && body[i] == ',') { ++i; continue; }
                if (i < body.size() && body[i] == ']') { ++i; break; }
                return false;
            }
        } else {
            if (!skip_json_value(body, i)) return false;
        }
        skip_ws(body, i);
        if (i < body.size() && body[i] == ',') { ++i; continue; }
        if (i < body.size() && body[i] == '}') break;
        return false;
    }
    return have_cmd && !cmd.empty();
}

// ---- 设置（语言 / 外观）持久化 ----

const char* kSettingsPath = "/data/adb/omk/webui-settings.json";

std::string load_settings_json() {
    std::string s = read_file_str(kSettingsPath, 64 * 1024);
    size_t b = 0, e = s.size();
    while (b < e && (unsigned char)s[b] <= ' ') ++b;
    while (e > b && (unsigned char)s[e - 1] <= ' ') --e;
    s = s.substr(b, e - b);
    if (s.size() < 2 || s.front() != '{' || s.back() != '}') return "{}";
    return s;
}

bool save_settings_json(const std::string& body) {
    if (body.size() > 64 * 1024) return false;
    size_t b = 0, e = body.size();
    while (b < e && (unsigned char)body[b] <= ' ') ++b;
    while (e > b && (unsigned char)body[e - 1] <= ' ') --e;
    std::string s = body.substr(b, e - b);
    if (s.size() < 2 || s.front() != '{' || s.back() != '}') return false;
    ::mkdir("/data/adb/omk", 0755);
    return write_file_atomic(kSettingsPath, s, 0600);
}

// ---- 应用列表 ----

std::string packages_json() {
    std::string raw, err;
    int rc = run_capture("/system/bin/pm list packages -U --show-versioncode", raw, err, 30000);
    if (rc != 0 || raw.find("package:") == std::string::npos) {
        raw.clear();
        run_capture("/system/bin/pm list packages -U", raw, err, 30000);
    }
    std::string out = "[";
    bool first = true;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t e = raw.find('\n', pos);
        if (e == std::string::npos) e = raw.size();
        std::string line = raw.substr(pos, e - pos);
        pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("package:", 0) != 0) continue;
        line = line.substr(8);
        std::string name;
        long long uid = -1, vc = -1;
        size_t p = 0;
        int idx = 0;
        while (p < line.size()) {
            size_t sp = line.find(' ', p);
            if (sp == std::string::npos) sp = line.size();
            std::string tok = line.substr(p, sp - p);
            p = sp + 1;
            if (idx++ == 0) name = tok;
            else if (tok.rfind("uid:", 0) == 0) uid = atoll(tok.c_str() + 4);
            else if (tok.rfind("versionCode:", 0) == 0) vc = atoll(tok.c_str() + 12);
        }
        if (name.empty()) continue;
        if (!first) out += ",";
        first = false;
        out += "{\"packageName\":\"" + json_escape(name) + "\",\"appName\":\"" + json_escape(name) + "\"";
        if (uid >= 0) out += ",\"uid\":" + std::to_string(uid);
        if (vc >= 0) out += ",\"versionCode\":" + std::to_string(vc);
        out += "}";
    }
    out += "]";
    return out;
}

// ---- 前端资源（嵌入在 .so 里，避免依赖额外文件） ----

const char* kKsuShimJs = R"JS((function(){
'use strict';
if(window.__omkShimLoaded)return;
window.__omkShimLoaded=1;
function token(){return window.__OMK_TOKEN||'';}
function normArgs(o){
  try{
    if(o===undefined||o===null||o==='')return [];
    var p=typeof o==='string'?JSON.parse(o):o;
    if(Array.isArray(p))return p.map(String);
    if(p&&Array.isArray(p.args))return p.args.map(String);
  }catch(e){}
  return [];
}
function post(body,cb){
  var x=new XMLHttpRequest();
  x.open('POST','/api/exec',true);
  x.setRequestHeader('Content-Type','application/json');
  var tk=token();if(tk)x.setRequestHeader('X-OMK-Token',tk);
  x.onload=function(){
    if(x.status===401&&!sessionStorage.getItem('omk401')){sessionStorage.setItem('omk401','1');location.reload();return;}
    sessionStorage.removeItem('omk401');
    var j;try{j=JSON.parse(x.responseText);}catch(e){j={errno:1,stdout:'',stderr:String(e)};}
    if(typeof j.errno!=='number')j.errno=1;
    cb(j);
  };
  x.onerror=function(){cb({errno:1,stdout:'',stderr:'network error'});if(!sessionStorage.getItem('omknet')){sessionStorage.setItem('omknet','1');location.reload();}};
  x.send(JSON.stringify(body));
}
function exec(cmd,opts,cb){
  function ret(code,out,err){try{if(typeof cb==='function')cb(code,out,err);else if(typeof cb==='string'&&typeof window[cb]==='function')window[cb](code,out,err);}catch(e){}}
  if(typeof cmd!=='string'||!cmd.length){ret(13,'','command not allowed');return;}
  post({cmd:cmd,args:normArgs(opts)},function(j){ret(j.errno,j.stdout,j.stderr);});
}
function spawn(cmd,args,opts,emName){
  var em=window[emName];
  function finish(j){
    if(!em)return;
    try{
      if(j.stdout)em.stdout.emit('data',j.stdout);
      if(j.stderr)em.stderr.emit('data',j.stderr);
      em.emit('exit',j.errno);
    }catch(e){try{em.emit('error',e);}catch(e2){}}
  }
  if(typeof cmd!=='string'||!cmd.length){finish({errno:13,stdout:'',stderr:'command not allowed'});return;}
  post({cmd:cmd,args:normArgs(args)},finish);
}
function getPackagesInfo(input){
  var list=window.__omk_pkgs||[];
  try{
    var req=typeof input==='string'?JSON.parse(input):input;
    if(!Array.isArray(req))req=[req];
    if(!req.length)return '[]';
    var by={};
    for(var i=0;i<list.length;i++){if(list[i]&&list[i].packageName)by[list[i].packageName]=list[i];}
    var out=[];
    for(var j=0;j<req.length;j++){
      var name=typeof req[j]==='string'?req[j]:(req[j]&&req[j].packageName);
      if(!name)continue;
      out.push(by[name]||{packageName:name,appName:name});
    }
    return JSON.stringify(out);
  }catch(e){return '[]';}
}
window.ksu={
  exec:exec,
  spawn:spawn,
  getPackagesInfo:getPackagesInfo,
  enableEdgeToEdge:function(){},
  enableInsets:function(){},
  toast:function(){}
};
try{
  var x=new XMLHttpRequest();x.open('GET','/api/packages',false);
  var tk=token();if(tk)x.setRequestHeader('X-OMK-Token',tk);
  x.send(null);
  var arr=JSON.parse(x.responseText);
  if(Array.isArray(arr))window.__omk_pkgs=arr;
}catch(e){}
})();
)JS";

const char* kOmkColorsCss = R"CSS(:root{
--m-color-background: #FEF7FF;
--m-color-on-background: #1D1B20;
--m-color-primary: #6750A4;
--m-color-on-primary: #FFFFFF;
--m-color-surface: #FEF7FF;
--m-color-on-surface: #1D1B20;
--m-color-outline: #79747E;
}
)CSS";

const char* kOmkInsetsCss = R"CSS(:root{--top-inset: env(safe-area-inset-top, 0px);--bottom-inset: env(safe-area-inset-bottom, 0px);--left-inset: env(safe-area-inset-left, 0px);--right-inset: env(safe-area-inset-right, 0px);})CSS";

std::string g_priv;
std::string g_token;

std::string make_token() {
    unsigned char buf[16];
    FILE* f = fopen("/dev/urandom", "rb");
    bool ok = f && fread(buf, 1, sizeof(buf), f) == sizeof(buf);
    if (f) fclose(f);
    if (!ok) {
        uint64_t v = (uint64_t)time(nullptr) ^ ((uint64_t)getpid() << 32);
        for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = (unsigned char)((v >> ((i % 8) * 8)) ^ (i * 131));
    }
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(buf) * 2);
    for (unsigned char c : buf) { out += hex[c >> 4]; out += hex[c & 15]; }
    return out;
}

bool is_loopback(mg_connection* conn) {
    const struct mg_request_info* ri = mg_get_request_info(conn);
    if (!ri || ri->remote_addr[0] == 0) return false;
    const char* a = ri->remote_addr;
    return strncmp(a, "127.", 4) == 0 || strcmp(a, "::1") == 0 || strcmp(a, "::ffff:127.0.0.1") == 0;
}

bool token_ok(mg_connection* conn) {
    const char* h = mg_get_header(conn, "X-OMK-Token");
    return h && !g_token.empty() && g_token == h;
}

bool origin_ok(mg_connection* conn) {
    const char* vals[2] = { mg_get_header(conn, "Origin"), mg_get_header(conn, "Referer") };
    for (const char* v : vals) {
        if (!v || !*v) continue;
        if (strncmp(v, "http://127.0.0.1", 16) != 0 &&
            strncmp(v, "http://localhost", 16) != 0 &&
            strncmp(v, "https://127.0.0.1", 17) != 0)
            return false;
    }
    return true;
}

std::string render_index_html() {
    std::string tpl = read_file_str(g_priv + "/webroot/index.html", 512 * 1024);
    if (tpl.empty()) return {};
    replace_all_str(tpl, "__OMK_TOKEN__", g_token);
    replace_all_str(tpl, "__OMK_SETTINGS__", json_for_script(load_settings_json()));
    return tpl;
}

class OmkWebUI : public kernel_module::WebUIHttpHandler {
public:
    void onPrepareCreate(const char* root_key, const char* module_private_dir, uint32_t port) override {
        (void)root_key;
        if (module_private_dir && *module_private_dir) {
            g_priv = module_private_dir;
            while (!g_priv.empty() && g_priv.back() == '/') g_priv.pop_back();
        }
        if (g_token.empty()) g_token = make_token();
        printf("[%s] webui on port %u priv=%s\n", kTag, port, g_priv.c_str());
        fflush(stdout);
    }

    bool handleGet(CivetServer*, mg_connection* conn, const std::string& path,
                   const std::string&) override {
        if (!is_loopback(conn)) return kernel_module::webui::send_text(conn, 403, "loopback only");
        kernel_module::webui::KvMap no_store{{"Cache-Control", "no-store"}};
        if (path == "/" || path == "/index.html") {
            std::string html = render_index_html();
            if (html.empty()) return kernel_module::webui::send_text(conn, 500, "index.html missing");
            return kernel_module::webui::send_html(conn, 200, html, &no_store);
        }
        if (path == "/omk-ksu-shim.js") {
            return kernel_module::webui::send_bytes(conn, 200, "application/javascript; charset=utf-8",
                kKsuShimJs, strlen(kKsuShimJs), &no_store);
        }
        if (path == "/module_dir.txt") {
            if (!token_ok(conn)) return kernel_module::webui::send_text(conn, 401, "unauthorized");
            return kernel_module::webui::send_text(conn, 200, g_priv, &no_store);
        }
        if (path == "/api/packages") {
            if (!token_ok(conn)) return kernel_module::webui::send_text(conn, 401, "unauthorized");
            return kernel_module::webui::send_json(conn, 200, packages_json(), &no_store);
        }
        if (path == "/api/settings") {
            if (!token_ok(conn)) return kernel_module::webui::send_text(conn, 401, "unauthorized");
            return kernel_module::webui::send_json(conn, 200, load_settings_json(), &no_store);
        }
        if (path == "/internal/insets.css") {
            return kernel_module::webui::send_bytes(conn, 200, "text/css; charset=utf-8",
                kOmkInsetsCss, strlen(kOmkInsetsCss), &no_store);
        }
        if (path == "/internal/colors.css") {
            return kernel_module::webui::send_bytes(conn, 200, "text/css; charset=utf-8",
                kOmkColorsCss, strlen(kOmkColorsCss), &no_store);
        }
        return false;
    }

    bool handlePost(CivetServer*, mg_connection* conn, const std::string& path,
                    const std::string& body) override {
        if (!is_loopback(conn)) return kernel_module::webui::send_text(conn, 403, "loopback only");
        if (!origin_ok(conn)) return kernel_module::webui::send_text(conn, 403, "bad origin");
        if (!token_ok(conn)) return kernel_module::webui::send_text(conn, 401, "unauthorized");
        kernel_module::webui::KvMap no_store{{"Cache-Control", "no-store"}};
        if (path == "/api/exec") {
            std::string cmd;
            std::vector<std::string> args;
            if (body.size() > 2 * 1024 * 1024 || !parse_exec_body(body, cmd, args))
                return kernel_module::webui::send_json(conn, 400,
                    "{\"errno\":2,\"stdout\":\"\",\"stderr\":\"bad request\"}", &no_store);
            std::string full = cmd;
            for (const auto& a : args) { full += ' '; full += shell_quote_arg(a); }
            // keymint 诊断要查询系统 KeyMint HAL（service_manager find）；在 shell 域
            // 会被 servicemanager 按调用者 SID 拒绝（comm 白名单 Hook 拦不到），
            // 这里先写 /proc/self/attr/current 切到 keystore 域再执行。
            bool diag_cmd = cmd.find("--webui-get-diagnostics") != std::string::npos;
            for (const auto& a : args)
                if (a == "--webui-get-diagnostics") diag_cmd = true;
            if (diag_cmd)
                full = "echo -n u:r:keystore:s0 > /proc/self/attr/current 2>/dev/null; " + full;
            int timeout_ms = 120000;
            if (cmd.find("--webui-fetch-security-bulletin") != std::string::npos ||
                cmd.find("--webui-export-logs") != std::string::npos ||
                cmd.find("--webui-repair-rkp") != std::string::npos ||
                cmd.find("--webui-purge-app-keys") != std::string::npos ||
                cmd.find("--webui-rkp-issue") != std::string::npos)
                timeout_ms = 300000;
            std::string out, err;
            int rc = run_capture(full, out, err, timeout_ms);
            std::string json = "{\"errno\":" + std::to_string(rc) +
                               ",\"stdout\":\"" + json_escape(out) +
                               "\",\"stderr\":\"" + json_escape(err) + "\"}";
            return kernel_module::webui::send_json(conn, 200, json, &no_store);
        }
        if (path == "/api/settings") {
            bool ok = save_settings_json(body);
            return kernel_module::webui::send_json(conn, 200, ok ? "{\"ok\":true}" : "{\"ok\":false}", &no_store);
        }
        return false;
    }
};

}  // namespace
