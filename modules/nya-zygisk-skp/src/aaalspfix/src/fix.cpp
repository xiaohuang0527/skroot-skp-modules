// aaalspfix: make LSPosed's system-server bootstrap find the lspd bridge.
//
// In Android 17 on this device, android.os.ServiceManager.getService() called
// inside system_server returns the local SerialService binder (a local
// ISerialManager$Stub) instead of the "serial" entry that lspbridge put in
// servicemanager. LSPosed's native RequestSystemServerBinder then talks to
// that local stub and gets a SecurityException.
//
// ServiceManager.getService() checks its private static cache (sCache) first.
// This module queries servicemanager directly (bypassing getNativeServiceManager)
// over BinderInternal.getContextObject(), fetches the "serial" binder that
// lspbridge registered (the g1 proxy), and stores it into sCache["serial"]
// before zygisk_lsposed's postServerSpecialize runs.
#include <jni.h>
#include <android/log.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include "zygisk.h"

#define LOG_TAG "ETAFIX"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

static jobject g_serial = nullptr; // jobject is global ref across calls
static bool g_done = false;

static void clearEx(JNIEnv* env, const char* where) {
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        LOGI("cleared exception at %s", where);
    }
}

static jobject rawGetService(JNIEnv* env, const char* name, const char* tag) {
    jclass biCls = env->FindClass("com/android/internal/os/BinderInternal");
    if (!biCls) { clearEx(env, "FindClass BinderInternal"); return nullptr; }
    jmethodID gco = env->GetStaticMethodID(biCls, "getContextObject", "()Landroid/os/IBinder;");
    if (!gco) { clearEx(env, "GetStaticMethodID getContextObject"); return nullptr; }
    jobject ctx = env->CallStaticObjectMethod(biCls, gco);
    env->DeleteLocalRef(biCls);
    if (env->ExceptionCheck()) { clearEx(env, "getContextObject"); return nullptr; }
    if (!ctx) { LOGI("[%s] context object is null", tag); return nullptr; }

    jclass parcelCls = env->FindClass("android/os/Parcel");
    jmethodID obtain = env->GetStaticMethodID(parcelCls, "obtain", "()Landroid/os/Parcel;");
    jobject data = env->CallStaticObjectMethod(parcelCls, obtain);
    jobject reply = env->CallStaticObjectMethod(parcelCls, obtain);
    jmethodID wit = env->GetMethodID(parcelCls, "writeInterfaceToken", "(Ljava/lang/String;)V");
    jmethodID ws = env->GetMethodID(parcelCls, "writeString", "(Ljava/lang/String;)V");
    jmethodID readex = env->GetMethodID(parcelCls, "readException", "()V");
    jmethodID rsb = env->GetMethodID(parcelCls, "readStrongBinder", "()Landroid/os/IBinder;");
    jmethodID recycle = env->GetMethodID(parcelCls, "recycle", "()V");
    jclass ibCls = env->FindClass("android/os/IBinder");
    jmethodID transact = env->GetMethodID(ibCls, "transact", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z");
    if (!obtain || !wit || !ws || !readex || !rsb || !recycle || !transact) {
        clearEx(env, "GetMethodID parcel/ibinder");
        return nullptr;
    }

    jstring tok = env->NewStringUTF("android.os.IServiceManager");
    env->CallVoidMethod(data, wit, tok);
    jstring nm = env->NewStringUTF(name);
    env->CallVoidMethod(data, ws, nm);

    jboolean ok = env->CallBooleanMethod(ctx, transact, (jint)1, data, reply, (jint)0);
    if (env->ExceptionCheck()) { clearEx(env, "transact getService"); }
    env->CallVoidMethod(reply, readex);
    if (env->ExceptionCheck()) { clearEx(env, "readException"); }
    jobject svc = nullptr;
    if (ok) {
        svc = env->CallObjectMethod(reply, rsb);
        if (env->ExceptionCheck()) { clearEx(env, "readStrongBinder"); svc = nullptr; }
    }
    env->CallVoidMethod(data, recycle);
    env->CallVoidMethod(reply, recycle);
    env->DeleteLocalRef(tok);
    env->DeleteLocalRef(nm);
    env->DeleteLocalRef(ctx);
    env->DeleteLocalRef(parcelCls);
    env->DeleteLocalRef(ibCls);
    if (env->ExceptionCheck()) clearEx(env, "end rawGetService");
    return svc; // local ref
}

// Ask the g1 "serial" bridge for the LSPosed LSPSystemServerService binder
// (g1 transaction code 1 -> writes the binder stored by lspd's cmd2 "put").
static jobject bridgeGet(JNIEnv* env, jobject g1, const char* tag) {
    if (!g1) return nullptr;
    jclass parcelCls = env->FindClass("android/os/Parcel");
    jmethodID obtain = env->GetStaticMethodID(parcelCls, "obtain", "()Landroid/os/Parcel;");
    jmethodID rsb = env->GetMethodID(parcelCls, "readStrongBinder", "()Landroid/os/IBinder;");
    jmethodID rInt = env->GetMethodID(parcelCls, "readInt", "()I");
    (void)rInt;
    jobject data = env->CallStaticObjectMethod(parcelCls, obtain);
    jobject reply = env->CallStaticObjectMethod(parcelCls, obtain);
    jclass ibCls = env->FindClass("android/os/IBinder");
    jmethodID transact = env->GetMethodID(ibCls, "transact", "(ILandroid/os/Parcel;Landroid/os/Parcel;I)Z");
    jboolean ok = env->CallBooleanMethod(g1, transact, (jint)1, data, reply, (jint)0);
    if (env->ExceptionCheck()) { clearEx(env, "bridge transact"); ok = JNI_FALSE; }
    jobject b = nullptr;
    if (ok) {
        b = env->CallObjectMethod(reply, rsb);
        if (env->ExceptionCheck()) { clearEx(env, "bridge readStrongBinder"); b = nullptr; }
    }
    LOGI("[%s] bridge code1 ok=%d binder=%p", tag, (int)ok, (void*)b);
    env->DeleteLocalRef(data);
    env->DeleteLocalRef(reply);
    env->DeleteLocalRef(parcelCls);
    env->DeleteLocalRef(ibCls);
    return b;
}

static bool isSystemServer(void) {
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[128] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    return strstr(buf, "system_server") != nullptr;
}

static void ensureSerialProxy(JNIEnv* env, const char* tag) {
    if (!env) return;
    if (g_done) return;
    if (!isSystemServer()) return;
    clearEx(env, tag);
    jobject g1 = rawGetService(env, "serial", tag);
    if (!g1) { LOGI("[%s] rawGetService(serial) is null", tag); return; }

    // Wait (short) until lspd has "put" its LSPSystemServerService binder into g1.
    jobject bridge = nullptr;
    for (int i = 0; i < 40; i++) {
        bridge = bridgeGet(env, g1, tag);
        if (bridge) break;
        usleep(50000);
    }
    if (!bridge) { LOGI("[%s] bridge binder still null, giving up", tag); env->DeleteLocalRef(g1); return; }

    jclass sm = env->FindClass("android/os/ServiceManager");
    if (!sm) { clearEx(env, "FindClass ServiceManager"); return; }
    jfieldID fid = env->GetStaticFieldID(sm, "sCache", "Ljava/util/Map;");
    if (!fid) { clearEx(env, "GetStaticFieldID sCache"); return; }
    jobject map = env->GetStaticObjectField(sm, fid);
    if (!map) { LOGI("[%s] sCache null", tag); return; }
    jclass mapCls = env->FindClass("java/util/Map");
    jmethodID put = env->GetMethodID(mapCls, "put", "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    if (!put) { clearEx(env, "GetMethodID Map.put"); return; }
    jstring key = env->NewStringUTF("serial");
    jobject prev = env->CallObjectMethod(map, put, key, g1);
    if (env->ExceptionCheck()) clearEx(env, "Map.put sCache");
    else {
        LOGI("[%s] sCache[serial] <- g1 proxy %p (bridge=%p, prev=%p)", tag, (void*)g1, (void*)bridge, (void*)prev);
        g_done = true;
    }
    if (prev) env->DeleteLocalRef(prev);
    env->DeleteLocalRef(key);
    env->DeleteLocalRef(mapCls);
    env->DeleteLocalRef(map);
    env->DeleteLocalRef(sm);
    env->DeleteLocalRef(bridge);
    env->DeleteLocalRef(g1);
    clearEx(env, "end ensure");
}

class LspSerialCacheFix : public zygisk::ModuleBase {
public:
    void onLoad(zygisk::Api* api, JNIEnv* env) override {
        api_ = api;
        env_ = env;
        ensureSerialProxy(env_, "onLoad");
    }
    void preServerSpecialize(zygisk::ServerSpecializeArgs* args) override {
        (void)args;
        ensureSerialProxy(env_, "preServer");
    }
    void postServerSpecialize(const zygisk::ServerSpecializeArgs* args) override {
        (void)args;
        ensureSerialProxy(env_, "postServer");
        // Done: the proxy is cached in ServiceManager.sCache. Let the zygisk
        // runtime unmap this module (memfd:runtime-ext) so no leftover module
        // mapping remains in system_server (and none gets inherited by apps).
        if (api_) api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }
    void postAppSpecialize(const zygisk::AppSpecializeArgs* args) override {
        (void)args;
        // This module only does work in system_server; in ordinary app processes
        // it is pointless. Request unload so that /proc/self/maps keeps no
        // memfd:runtime-ext mapping (Zygisk/春秋 signature).
        if (api_) api_->setOption(zygisk::DLCLOSE_MODULE_LIBRARY);
    }
private:
    zygisk::Api* api_ = nullptr;
    JNIEnv* env_ = nullptr;
};

REGISTER_ZYGISK_MODULE(LspSerialCacheFix)
