// OpenXR translation layer: replaces Steam Link VR's libopenxr_loader.so and forwards to Huawei's
// legacy loader (libopenxr_loader_hvr.so), working around the runtime quirks recorded in
// alvr-openxr-v20/wiki/Huawei-VR-Porting-Notes.md.
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#define XR_USE_TIMESPEC
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <android/bitmap.h>
#include <android/imagedecoder.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <dlfcn.h>
#include <jni.h>
#include <link.h>
#include <pthread.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define CGLTF_IMPLEMENTATION
#include <cgltf.h>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Huawei's logd drops info/warn under load, so everything is logged as error.
#define LOG(...) __android_log_print(ANDROID_LOG_ERROR, "HvrShim", __VA_ARGS__)
#define EXPORT extern "C" __attribute__((visibility("default")))
#define CHECK_LOG(call)                                    \
    do {                                                   \
        static int n_;                                     \
        XrResult r_ = (call);                              \
        if (r_ != XR_SUCCESS && n_++ < 20) LOG("%s -> %d", #call, r_); \
    } while (0)

namespace {

void *g_hvr;                       // Huawei loader
XrInstance g_instance;
XrSession g_session;
std::atomic<ANativeWindow *> g_window{nullptr};

// Huawei's JNI helpers detach a thread they had to attach, which invalidates their own references, so
// every thread that calls the runtime is kept attached until it exits.
JavaVM *g_vm;
struct Attached {
    bool mine = false;
    Attached() {
        JNIEnv *env;
        if (g_vm && g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_EDETACHED)
            mine = g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK;
    }
    ~Attached() { if (mine) g_vm->DetachCurrentThread(); }
};
void attachThread() { thread_local Attached a; }

#define REAL(fn) (attachThread(), [] { static auto f = (PFN_##fn)dlsym(g_hvr, #fn); return f; }())

// ---------------------------------------------------------------- EGL
std::recursive_mutex g_eglLock;
EGLDisplay g_dpy;
EGLContext g_appCtx, g_rtCtx;
EGLSurface g_rtSurf, g_rtPbuf;  // Huawei takes the window surface once the session begins

// Saves the app's EGL binding, optionally binds the runtime's own context, restores on exit.
// Huawei binds its context on whatever thread calls it, so every runtime call that may do that is
// wrapped.
bool g_sessionBegun;
struct RtScope {
    EGLDisplay dpy = eglGetCurrentDisplay();
    EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
    EGLContext ctx = eglGetCurrentContext();
    bool locked;
    explicit RtScope(bool bind = true) : locked(bind) {
        if (locked) {
            g_eglLock.lock();
            current();
        }
    }
    void current() {
        if (!g_rtCtx || eglGetCurrentContext() == g_rtCtx) return;
        if (!g_sessionBegun && eglMakeCurrent(g_dpy, g_rtSurf, g_rtSurf, g_rtCtx)) return;
        static int n;
        if (!eglMakeCurrent(g_dpy, g_rtPbuf, g_rtPbuf, g_rtCtx) && n++ < 20)
            LOG("bind runtime context failed 0x%x", eglGetError());
    }
    ~RtScope() {
        // A switch makes the driver flush, so only undo one that happened.
        if (g_dpy && (eglGetCurrentContext() != ctx || eglGetCurrentSurface(EGL_DRAW) != draw ||
                      eglGetCurrentSurface(EGL_READ) != read))
            eglMakeCurrent(dpy ? dpy : g_dpy, draw, read, ctx);
        if (locked) g_eglLock.unlock();
    }
};

bool createRuntimeContext(const XrGraphicsBindingOpenGLESAndroidKHR &app, EGLConfig *cfgOut) {
    g_dpy = app.display;
    g_appCtx = app.context;
    for (int i = 0; i < 500 && !g_window; i++) usleep(10000);
    if (!g_window) { LOG("no native window"); return false; }
    EGLint n = 0;
    eglGetConfigs(g_dpy, nullptr, 0, &n);
    std::vector<EGLConfig> cfgs(n);
    eglGetConfigs(g_dpy, cfgs.data(), n, &n);
    for (EGLConfig c : cfgs) {
        auto attr = [&](EGLint a) { EGLint v = 0; eglGetConfigAttrib(g_dpy, c, a, &v); return v; };
        const EGLint both = EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
        if (!(attr(EGL_RENDERABLE_TYPE) & EGL_OPENGL_ES3_BIT_KHR) || (attr(EGL_SURFACE_TYPE) & both) != both)
            continue;
        if (attr(EGL_RED_SIZE) != 8 || attr(EGL_GREEN_SIZE) != 8 || attr(EGL_BLUE_SIZE) != 8 ||
            attr(EGL_ALPHA_SIZE) != 8 || attr(EGL_DEPTH_SIZE) != 24 || attr(EGL_STENCIL_SIZE) != 0 ||
            attr(EGL_SAMPLES) != 0)
            continue;
        const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        g_rtCtx = eglCreateContext(g_dpy, c, g_appCtx, ctxAttr);
        if (!g_rtCtx) { LOG("eglCreateContext(shared) failed 0x%x", eglGetError()); return false; }
        g_rtSurf = eglCreateWindowSurface(g_dpy, c, g_window.load(), nullptr);
        if (!g_rtSurf) { LOG("eglCreateWindowSurface failed 0x%x", eglGetError()); return false; }
        const EGLint pbAttr[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        g_rtPbuf = eglCreatePbufferSurface(g_dpy, c, pbAttr);
        *cfgOut = c;
        return true;
    }
    LOG("no Huawei-compatible EGL config");
    return false;
}

// ---------------------------------------------------------------- runtime loading
// Same steps as ALVR's hvr.rs: Huawei's LibUpdateClient makes libvrsdk.so from the SDK server app
// visible to this process.
void loadHuaweiRuntime(JavaVM *vm, jobject activity) {
    JNIEnv *env = nullptr;
    vm->AttachCurrentThread(&env, nullptr);
    jclass actCls = env->GetObjectClass(activity);
    jobject loader = env->CallObjectMethod(
        activity, env->GetMethodID(actCls, "getClassLoader", "()Ljava/lang/ClassLoader;"));
    jclass loaderCls = env->GetObjectClass(loader);
    jmethodID loadClass = env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jclass cls = (jclass)env->CallObjectMethod(loader, loadClass, env->NewStringUTF("com.huawei.hvr.LibUpdateClient"));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); return; }
    jobject updater = env->NewObject(cls, env->GetMethodID(cls, "<init>", "(Landroid/content/Context;)V"), activity);
    jboolean updated = env->ExceptionCheck() ? false
                       : env->CallBooleanMethod(updater, env->GetMethodID(cls, "runUpdate", "()Z"));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); updated = false; }
    LOG("LibUpdateClient.runUpdate = %d", updated);
    if (updated) return;
    jmethodID getPath = env->GetStaticMethodID(cls, "getVrSdkLibPath", "(Landroid/content/Context;)Ljava/lang/String;");
    jstring dir = (jstring)env->CallStaticObjectMethod(cls, getPath, activity);
    if (env->ExceptionCheck() || !dir) { env->ExceptionDescribe(); env->ExceptionClear(); LOG("no VR SDK path"); return; }
    const char *d = env->GetStringUTFChars(dir, nullptr);
    std::string path = std::string(d) + "/libvrsdk.so";
    env->ReleaseStringUTFChars(dir, d);
    jclass sys = env->FindClass("java/lang/System");
    env->CallStaticVoidMethod(sys, env->GetStaticMethodID(sys, "load", "(Ljava/lang/String;)V"),
                              env->NewStringUTF(path.c_str()));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    LOG("System.load(%s)", path.c_str());
}

// ---------------------------------------------------------------- spaces
// Huawei anchors a reference space to the head pose at creation time and only gets STAGE right once
// the session runs, so app reference spaces are virtual and created on the first frame.
struct Space {
    XrReferenceSpaceType type;
    XrPosef pose;
    XrSpace real;
};
std::mutex g_spaceLock;
std::set<Space *> g_spaces;
XrSpace g_viewSpace, g_stageSpace;

// Without the 6DoF kit the glasses only sense rotation, and their one controller, the CF20, likewise. Then the
// stage's origin is the head, so the floor goes a standing person's eye height below it.
bool g_3dof;
constexpr float kEyeHeight = 1.6f;

XrSpace realSpace(XrSpace s) {
    std::lock_guard<std::mutex> l(g_spaceLock);
    auto it = g_spaces.find(reinterpret_cast<Space *>(s));
    return it == g_spaces.end() ? s : (*it)->real;
}

XrSpace makeReference(XrReferenceSpaceType type, XrPosef pose) {
    XrReferenceSpaceCreateInfo ci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    ci.referenceSpaceType = type;
    if (g_3dof && type == XR_REFERENCE_SPACE_TYPE_STAGE) pose.position.y -= kEyeHeight;
    ci.poseInReferenceSpace = pose;
    XrSpace s = XR_NULL_HANDLE;
    CHECK_LOG(REAL(xrCreateReferenceSpace)(g_session, &ci, &s));
    return s;
}

void createPendingSpaces() {
    std::lock_guard<std::mutex> l(g_spaceLock);
    for (Space *s : g_spaces)
        if (!s->real) s->real = makeReference(XR_REFERENCE_SPACE_TYPE_STAGE, s->pose);
    if (!g_stageSpace) g_stageSpace = makeReference(XR_REFERENCE_SPACE_TYPE_STAGE, {{0, 0, 0, 1}, {0, 0, 0}});
    if (!g_viewSpace) g_viewSpace = makeReference(XR_REFERENCE_SPACE_TYPE_VIEW, {{0, 0, 0, 1}, {0, 0, 0}});
}

XrVector3f rotate(const XrQuaternionf &q, const XrVector3f &v) {
    XrVector3f t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z,
            v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}

// ---------------------------------------------------------------- swapchains
// The app renders into textures owned here; Huawei's swapchain is only touched inside xrEndFrame,
// because its images are empty until acquired and calls outside a frame kill the process.
constexpr uint32_t kImages = 3;
struct Swapchain {
    XrSwapchainCreateInfo info;
    GLuint tex[kImages];
    GLsync fence[kImages];
    uint32_t next = 0, acquired = 0;
    int released = -1;
};

// Acquires the next Huawei image, lets draw() fill it with the runtime context bound, releases it.
template <typename F> void fillImage(RtScope &rt, XrSwapchain out, F draw) {
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wi.timeout = XR_INFINITE_DURATION;
    XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    uint32_t idx = 0, count = 0;
    CHECK_LOG(REAL(xrAcquireSwapchainImage)(out, &ai, &idx));
    CHECK_LOG(REAL(xrWaitSwapchainImage)(out, &wi));
    REAL(xrEnumerateSwapchainImages)(out, 0, &count, nullptr);
    std::vector<XrSwapchainImageOpenGLESKHR> imgs(count, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
    REAL(xrEnumerateSwapchainImages)(out, count, &count, (XrSwapchainImageBaseHeader *)imgs.data());
    rt.current();  // the calls above may have rebound Huawei's context
    static int errs;
    if (idx < count && imgs[idx].image) {
        while (glGetError()) {}
        draw(imgs[idx].image);
        GLenum e = glGetError();
        if (e && errs++ < 10) LOG("fill gl error 0x%x", e);
        glFlush();
    } else if (errs++ < 10) LOG("Huawei image %u of %u has no texture", idx, count);
    CHECK_LOG(REAL(xrReleaseSwapchainImage)(out, &ri));
    rt.current();
}

XrSwapchain makeHuaweiSwapchain(uint32_t w, uint32_t h) {
    XrSwapchainCreateInfo c{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    c.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    c.format = GL_RGBA8;
    c.width = w;
    c.height = h;
    c.sampleCount = c.arraySize = c.mipCount = c.faceCount = 1;
    XrSwapchain out = XR_NULL_HANDLE;
    XrResult r = REAL(xrCreateSwapchain)(g_session, &c, &out);
    LOG("Huawei swapchain %ux%u -> %d", w, h, r);
    return out;
}

// Huawei's xrWaitFrame blocks forever after a frame without layers, so empty frames show black.
constexpr uint32_t kBlankSize = 256;
XrSwapchain g_blank;
void blankLayer(RtScope &rt, XrCompositionLayerProjection &l, XrCompositionLayerProjectionView v[2]) {
    if (!g_blank) g_blank = makeHuaweiSwapchain(kBlankSize, kBlankSize);
    fillImage(rt, g_blank, [](GLuint image) {
        GLuint fbo;
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image, 0);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDeleteFramebuffers(1, &fbo);
    });
    for (int e = 0; e < 2; e++) {
        v[e] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        v[e].pose.orientation.w = 1;
        v[e].fov = {-0.8f, 0.8f, 0.8f, -0.8f};
        v[e].subImage.swapchain = g_blank;
        v[e].subImage.imageRect.extent = {(int32_t)kBlankSize, (int32_t)kBlankSize};
    }
    l = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    l.space = g_stageSpace;
    l.viewCount = 2;
    l.views = v;
}

// ---------------------------------------------------------------- compositor
// Huawei accepts one layer per frame; Steam Link's menus use several (room, panel quads, controllers),
// so those are merged here into one image per eye.
XrQuaternionf mul(const XrQuaternionf &a, const XrQuaternionf &b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
XrVector3f apply(const XrPosef &p, const XrVector3f &v) {
    XrVector3f r = rotate(p.orientation, v);
    return {r.x + p.position.x, r.y + p.position.y, r.z + p.position.z};
}
XrPosef inverse(const XrPosef &p) {
    XrQuaternionf q{-p.orientation.x, -p.orientation.y, -p.orientation.z, p.orientation.w};
    XrVector3f t = rotate(q, p.position);
    return {q, {-t.x, -t.y, -t.z}};
}
XrPosef compose(const XrPosef &a, const XrPosef &b) {
    return {mul(a.orientation, b.orientation), apply(a, b.position)};
}

GLuint compileShader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetShaderInfoLog(sh, sizeof(log), nullptr, log);
        LOG("compositor shader: %s", log);
    }
    return sh;
}

// Huawei's own controller models, embedded by build.sh's KIT_DIR.
#define EMBED_FILE(sym, file) \
    __asm__(".section .rodata\n.balign 16\n" #sym ":\n.incbin \"" file "\"\n" #sym "_end:\n.previous\n"); \
    extern "C" const uint8_t sym[], sym##_end[]
#define EMBED(sym, file) EMBED_FILE(sym, KIT_DIR "/" file)
EMBED(kKitLeft, "cv10_kit_left.glb");
EMBED(kKitRight, "cv10_kit_right.glb");
EMBED_FILE(kCf20, CF20_GLB);
EMBED_FILE(kPhone, PHONE_GLB);  // from Huawei's VR home

// The models are authored in Huawei's grip pose, which is its aim pose pitched up 30 degrees.
const XrPosef kModelInAim{{0.258819f, 0, 0, 0.965926f}, {0, 0, 0}};
// The CF20's own points straight ahead, and its ray starts at its front edge.
const XrPosef kCf20InAim{{0, 0, 0, 1}, {0, -0.014f, 0.048f}};
// The phone's is centred where the CF20's is, on the wrist, as in Huawei's VR home: screen up, top forward. Its
// ray starts at the top edge.
const XrPosef kPhoneInAim{{0, 0, 0, 1}, {0, 0, 0.08f}};
// The laser in SteamVR's model of the 6DoF controller, 39.4 degrees down. SteamVR keeps the laser of the first model
// it saw, so its models of the CF20 and the phone have this one too, and are tilted to fit.
const XrPosef kSteamVrLaser{{-0.337095f, 0, 0, 0.941471f}, {0, -0.039f, -0.007f}};
std::atomic<bool> g_phone;  // see updatePhoneInput

// The app's own pose spaces. It creates them before suggesting bindings, so which action is aim or
// grip is only known later; several menus each have their own, and only the active one can be located.
struct PoseSpace {
    XrAction action;
    int hand;
    XrSpace space;
};
std::vector<PoseSpace> g_poseSpaces;
// Huawei's controller code has no locks, and Steam Link calls it from its events, menu and drawing threads at
// once. So only one call at a time gets there.
std::mutex g_inputLock;

// Huawei also reports a controller coming or going on a thread of its own, and frees that controller's data right
// there. When xrSyncActions was using the data, it went on to overwrite memory and the app crashed, often seconds
// later and somewhere else. So a report waits here for the next xrSyncActions. Those that xrSyncActions makes
// itself go straight through; it repeats them until they have.
void (*g_controllerReport)(int hand, int status);
void *g_vrsdk;  // libvrsdk.so
std::vector<std::pair<int, int>> g_reports;
std::mutex g_reportLock;
thread_local bool t_syncing;

void holdReport(int hand, int status) {
    if (t_syncing) return g_controllerReport(hand, status);
    LOG("controller %d now has status %d", hand, status);
    std::lock_guard<std::mutex> l(g_reportLock);
    g_reports.push_back({hand, status});
}
void deliverReports() {
    std::vector<std::pair<int, int>> reports;
    {
        std::lock_guard<std::mutex> l(g_reportLock);
        reports.swap(g_reports);
    }
    for (auto [hand, status] : reports) g_controllerReport(hand, status);
}
// Replaces the function's address in libvrsdk's table, which Huawei registers it from in xrCreateInstance or later.
int hookReports(dl_phdr_info *info, size_t, void *) {
    if (!info->dlpi_name || !strstr(info->dlpi_name, "libvrsdk.so")) return 0;
    void *lib = g_vrsdk = dlopen(info->dlpi_name, RTLD_NOW | RTLD_NOLOAD);
    void *real = lib ? dlsym(lib, "_ZN10Controller24controllerStatusCallBackEi21HVR_CONTROLLER_STATUS") : nullptr;
    int hooked = 0;
    for (int i = 0; real && i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type != PT_GNU_RELRO) continue;
        auto **slot = (void **)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        for (void **end = slot + info->dlpi_phdr[i].p_memsz / sizeof(*slot); slot < end; slot++) {
            const size_t page = sysconf(_SC_PAGESIZE);
            if (*slot != real || mprotect((void *)((uintptr_t)slot & ~(page - 1)), page, PROT_READ | PROT_WRITE)) continue;
            g_controllerReport = (void (*)(int, int))real;
            *slot = (void *)holdReport;
            hooked++;
        }
    }
    LOG("controller reports: %d of 2 addresses redirected", hooked);
    return 1;
}
std::set<XrAction> g_aimActions, g_gripActions;
XrAction g_stickX, g_stickY;
std::set<XrAction> g_padX, g_padY, g_padClick, g_padA, g_stickClick, g_trigger, g_backB, g_menu;
std::map<XrAction, int> g_batteryAbove;  // see batteryLevel
  // the CF20's

bool isHand(XrSpace s) {
    for (const PoseSpace &p : g_poseSpaces)
        if (p.space == s) return true;
    return false;
}

// Places the CF20, which only knows its rotation, with the arm model of Monado CV10 (cv10_arm_model_apply), which
// takes it from Huawei's: the torso turns towards where the head faces while the controller moves, so looking around
// does not move the hand, and raising the controller stretches the arm and shifts the elbow.
XrQuaternionf conjugate(const XrQuaternionf &q) { return {-q.x, -q.y, -q.z, q.w}; }
float angleBetween(const XrQuaternionf &a, const XrQuaternionf &b) {
    return 2 * acosf(fminf(fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w), 1));
}
// Normalized blend of two rotations, the short way round.
XrQuaternionf blendQuat(const XrQuaternionf &a, const XrQuaternionf &b, float t) {
    const float u = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -t : t, v = 1 - t;
    XrQuaternionf q{a.x * v + b.x * u, a.y * v + b.y * u, a.z * v + b.z * u, a.w * v + b.w * u};
    const float n = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}
// The wrist, from the controller's rotation and the head's pose in the stage.
XrVector3f armModel(const XrQuaternionf &orientation, const XrPosef &head, XrTime t) {  // with g_inputLock held
    static struct {
        XrQuaternionf torso, previous;
        XrTime time;
    } arm;
    // The model turns the torso a step per sample, so predictions a moment apart must not count as samples.
    if (!arm.time || t - arm.time >= 10000000) {
        const XrVector3f f = rotate(head.orientation, {0, 0, -1});
        XrQuaternionf facing = arm.time ? arm.torso : XrQuaternionf{0, 0, 0, 1};
        if (f.x * f.x + f.z * f.z > 0.000001f) {
            const float half = atan2f(-f.x, -f.z) / 2;
            facing = {0, sinf(half), 0, cosf(half)};
        }
        if (arm.time) {
            const float speed = angleBetween(orientation, arm.previous) / ((t - arm.time) * 1e-9f);
            arm.torso = blendQuat(arm.torso, facing, fminf(fmaxf((speed - 0.2f) / 45, 0), 0.1f));
        } else arm.torso = facing;
        arm.time = t;
        arm.previous = orientation;
    }
    const XrQuaternionf relative = mul(conjugate(arm.torso), orientation);
    const XrVector3f point = rotate(relative, {0, 0, -1});
    const float extension = fminf(fmaxf(asinf(fminf(fmaxf(point.y, -1), 1)) / (float)(M_PI / 3), 0), 1);
    // The shortest rotation from straight ahead to where it points, about an axis square to both.
    const float w = 1 - point.z, n = sqrtf(point.x * point.x + point.y * point.y + w * w);
    const XrQuaternionf swing = n > 0.001f ? XrQuaternionf{point.y / n, -point.x / n, 0, w / n} : XrQuaternionf{0, 1, 0, 0};
    const float turn = angleBetween(swing, {0, 0, 0, 1}) / (float)M_PI;
    const XrQuaternionf damped = blendQuat({0, 0, 0, 1}, swing, (1 - powf(turn, 6)) * (0.4f + 0.24f * extension));
    const XrQuaternionf forearm = mul(arm.torso, mul(conjugate(damped), relative));
    const XrVector3f elbow = rotate(arm.torso, {0.22f - 0.13f * extension, -0.75f + 0.20f * extension,
                                                0.26f - 0.10f * extension});
    const XrVector3f wrist = rotate(forearm, {0, 0, -0.65f}), &h = head.position;
    return {h.x + elbow.x + wrist.x, h.y + elbow.y + wrist.y, h.z + elbow.z + wrist.z};
}

bool place3Dof(XrAction action, int hand, XrSpace base, XrTime t, XrSpaceLocation *loc) {
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION}, in{XR_TYPE_SPACE_LOCATION};
    // Huawei gives one stage space's pose in another without any valid flags, and may flag only the head's rotation.
    if (hand != 1 || !(loc->locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) || !g_viewSpace || !g_stageSpace ||
        XR_FAILED(REAL(xrLocateSpace)(g_viewSpace, g_stageSpace, t, &head)) ||
        !(head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ||
        XR_FAILED(REAL(xrLocateSpace)(base, g_stageSpace, t, &in))) {
        loc->locationFlags = 0;
        return false;
    }
    // Huawei pitches the aim pose 30 degrees down from every controller's body, but the CF20 is pointed like a remote.
    // The model works in the stage, so that it does not depend on the space asked for.
    const XrQuaternionf q = mul(in.pose.orientation, mul(loc->pose.orientation, kModelInAim.orientation));
    const XrPosef aim = compose({q, armModel(q, head.pose, t)}, inverse(g_phone ? kPhoneInAim : kCf20InAim));
    // Steam Link passes the grip pose on to SteamVR, so there the laser is where the aim pose is here.
    loc->pose = compose(inverse(in.pose), g_gripActions.count(action) ? compose(aim, inverse(kSteamVrLaser)) : aim);
    loc->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                         XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
    return true;
}

bool locateHand(const std::set<XrAction> &actions, int hand, XrSpace base, XrTime t, XrPosef *pose) {
    std::lock_guard<std::mutex> l(g_inputLock);
    for (const PoseSpace &p : g_poseSpaces) {
        if (p.hand != hand || !actions.count(p.action)) continue;
        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
        if (XR_FAILED(REAL(xrLocateSpace)(p.space, base, t, &loc))) continue;
        if (g_3dof && !place3Dof(p.action, hand, base, t, &loc)) continue;
        if ((loc.locationFlags & 3) != 3) continue;
        const XrVector3f &x = loc.pose.position;
        if (!x.x && !x.y && !x.z) continue;  // sleeping, see xrLocateSpace
        *pose = loc.pose;
        return true;
    }
    return false;
}

// Whether Huawei takes its 3DoF input from the phone, as chosen for its VR home, instead of from the CF20. It asks
// libvrsdk as Huawei's xrGetControllerTypeHW does, which the runtime does not hand out.
void updatePhoneInput() {  // with g_inputLock held
    static int n;
    if (n++ % 30 || !g_vrsdk) return;
    attachThread();
    static auto framework = (void *(*)())dlsym(g_vrsdk, "_ZN12HvrFramework11GetInstanceEv");
    static auto isPhone = (bool (*)(void *))dlsym(g_vrsdk, "_ZN12HvrFramework17IsPhoneControllerEv");
    const bool now = framework && isPhone && isPhone(framework());
    if (now != g_phone || n == 1) LOG("phone input: %d (query %d)", now, framework && isPhone);
    g_phone = now;
}

struct ControllerModel {
    GLuint vao = 0, tex = 0;
    GLsizei count = 0;

    void load(const uint8_t *data, size_t size) {
        cgltf_options opt = {};
        cgltf_data *g = nullptr;
        if (cgltf_parse(&opt, data, size, &g) || cgltf_load_buffers(&opt, g, nullptr)) { LOG("bad controller GLB"); return; }
        const cgltf_primitive &p = g->meshes[0].primitives[0];
        std::vector<float> v(p.attributes[0].data->count * 8);
        for (size_t a = 0; a < p.attributes_count; a++) {
            cgltf_attribute_type t = p.attributes[a].type;
            size_t at = t == cgltf_attribute_type_position ? 0 : t == cgltf_attribute_type_normal ? 3 : 6;
            for (size_t i = 0; i < p.attributes[a].data->count; i++)
                cgltf_accessor_read_float(p.attributes[a].data, i, &v[i * 8 + at], at == 6 ? 2 : 3);
        }
        std::vector<uint32_t> idx(p.indices->count);
        for (size_t i = 0; i < idx.size(); i++) idx[i] = cgltf_accessor_read_index(p.indices, i);
        count = idx.size();
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        GLuint buf[2];
        glGenBuffers(2, buf);
        glBindBuffer(GL_ARRAY_BUFFER, buf[0]);
        glBufferData(GL_ARRAY_BUFFER, v.size() * 4, v.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buf[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * 4, idx.data(), GL_STATIC_DRAW);
        const int off[] = {0, 3, 6};
        for (int i = 0; i < 3; i++) {
            glEnableVertexAttribArray(i);
            glVertexAttribPointer(i, i == 2 ? 2 : 3, GL_FLOAT, GL_FALSE, 32, (void *)(intptr_t)(off[i] * 4));
        }
        glBindVertexArray(0);

        const cgltf_buffer_view *png = p.material->pbr_metallic_roughness.base_color_texture.texture->image->buffer_view;
        AImageDecoder *dec = nullptr;
        int r = AImageDecoder_createFromBuffer((const uint8_t *)png->buffer->data + png->offset, png->size, &dec);
        if (r == ANDROID_IMAGE_DECODER_SUCCESS) {
            AImageDecoder_setAndroidBitmapFormat(dec, ANDROID_BITMAP_FORMAT_RGBA_8888);
            const AImageDecoderHeaderInfo *h = AImageDecoder_getHeaderInfo(dec);
            int w = AImageDecoderHeaderInfo_getWidth(h), hgt = AImageDecoderHeaderInfo_getHeight(h);
            std::vector<uint8_t> px((size_t)w * hgt * 4);
            r = AImageDecoder_decodeImage(dec, px.data(), w * 4, px.size());
            AImageDecoder_delete(dec);
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, hgt, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
            glGenerateMipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        }
        LOG("controller model: %d indices, texture result %d, gl 0x%x", count, r, glGetError());
        cgltf_free(g);
    }
};

std::atomic<int64_t> g_displayTime{0};     // of the frame being drawn
std::atomic<int64_t> g_lastVideoImage{0};  // CLOCK_MONOTONIC ns
int64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

// The lenses enlarge the centre: there the display has 1039 pixels per unit of tangent, measured with a grid. The runtime
// recommends 1552 for the whole view, which is only 712. This gives 1057.
constexpr int32_t kEyeSize = 2304;
constexpr float kSharpness = 1.5f;
struct Compositor {
    GLuint program = 0, sampler = 0, vao = 0;
    GLint uPos, uUv, uMode, uRaw, uSharp;
    bool canReadRaw = false;
    std::map<GLuint, GLuint> targets;  // framebuffer of each Huawei image
    XrSwapchain eye[2] = {};
    int32_t w = 0, h = 0;
    ControllerModel models[2], phoneModel;
    bool phone = false;  // see phoneInput
    GLuint modelProgram = 0, depth = 0;

    void initModels() {
        models[0].load(kKitLeft, kKitLeft_end - kKitLeft);
        if (g_3dof) {
            models[1].load(kCf20, kCf20_end - kCf20);
            phoneModel.load(kPhone, kPhone_end - kPhone);
        } else models[1].load(kKitRight, kKitRight_end - kKitRight);
        GLuint vs = compileShader(GL_VERTEX_SHADER, "#version 300 es\n"
            "layout(location=0) in vec3 p; layout(location=1) in vec3 n; layout(location=2) in vec2 t;\n"
            "uniform vec4 q; uniform vec3 o; uniform float s; uniform vec4 f; out vec3 vn; out vec2 uv;\n"  // f: tan l, r, u, d
            "vec3 rot(vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }\n"
            "void main() { vec3 e = rot(p * s) + o; vn = rot(n); uv = t; const float a = 0.02, z = 20.0;\n"
            "  gl_Position = vec4((2.0 * e.x + (f.y + f.x) * e.z) / (f.y - f.x),\n"
            "                     (2.0 * e.y + (f.z + f.w) * e.z) / (f.z - f.w),\n"
            "                     (-(z + a) * e.z - 2.0 * z * a) / (z - a), -e.z); }");
        GLuint fs = compileShader(GL_FRAGMENT_SHADER, "#version 300 es\n"
            "precision mediump float; uniform sampler2D tex; in vec3 vn; in vec2 uv; out vec4 c;\n"
            "void main() { float d = max(dot(normalize(vn), normalize(vec3(0.2, 0.6, 0.8))), 0.0);\n"
            "  c = vec4(texture(tex, uv).rgb * (0.55 + 0.6 * d), 1.0); }");
        modelProgram = glCreateProgram();
        glAttachShader(modelProgram, vs);
        glAttachShader(modelProgram, fs);
        glLinkProgram(modelProgram);
        glGenRenderbuffers(1, &depth);
        glBindRenderbuffer(GL_RENDERBUFFER, depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
    }

    // Steam Link's menus only draw pointer rays; add the controllers themselves. SteamVR's video has its own.
    void drawModels(const XrCompositionLayerProjectionView &view, const XrPosef hand[2], const bool visible[2]) {
        if (!visible[0] && !visible[1]) return;
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
        glUseProgram(modelProgram);
        glBindSampler(0, 0);
        glUniform4f(glGetUniformLocation(modelProgram, "f"), tanf(view.fov.angleLeft), tanf(view.fov.angleRight),
                    tanf(view.fov.angleUp), tanf(view.fov.angleDown));
        for (int k = 0; k < 2; k++) {
            if (!visible[k]) continue;
            XrPosef m = compose(inverse(view.pose), hand[k]);
            glUniform4fv(glGetUniformLocation(modelProgram, "q"), 1, &m.orientation.x);
            glUniform3fv(glGetUniformLocation(modelProgram, "o"), 1, &m.position.x);
            const bool isPhone = k == 1 && phone;
            const ControllerModel &c = isPhone ? phoneModel : models[k];
            // Huawei's VR home shrinks the phone as it nears the head: by 0.4 of its distance's change from rest.
            const float away = sqrtf(m.position.x * m.position.x + m.position.y * m.position.y + m.position.z * m.position.z);
            glUniform1f(glGetUniformLocation(modelProgram, "s"), isPhone ? 0.6f + 0.4f * away / 0.873f : 1);
            glBindTexture(GL_TEXTURE_2D, c.tex);
            glBindVertexArray(c.vao);
            glDrawElements(GL_TRIANGLES, c.count, GL_UNSIGNED_INT, nullptr);
        }
        glBindVertexArray(0);
        glDisable(GL_DEPTH_TEST);
    }

    void init(int32_t width, int32_t height) {
        if (!program) {
            GLuint vs = compileShader(GL_VERTEX_SHADER, "#version 300 es\n"
                "uniform vec4 pos[4]; uniform vec4 rect; out vec2 uv;\n"
                "void main() { gl_Position = pos[gl_VertexID];\n"
                "  uv = rect.xy + rect.zw * vec2(gl_VertexID & 1, gl_VertexID >> 1); }");
            // The target holds sRGB-encoded bytes. raw: the texture's own are read undecoded, so they are copied
            // as they are, and only see-through premultiplied pixels need the slow conversion. Others are encoded
            // after sampling. mode: 0 opaque, 1 premultiplied alpha, 2 straight alpha. sharp: how much of the
            // difference to the pixels around to add, for the detail that filtering here and in Huawei's lens
            // correction blurs.
            GLuint fs = compileShader(GL_FRAGMENT_SHADER, "#version 300 es\n"
                "precision highp float; uniform sampler2D tex; uniform int mode; uniform bool raw; uniform float sharp; in vec2 uv; out vec4 c;\n"
                "void main() { vec4 t = texture(tex, uv); float a = mode == 0 ? 1.0 : t.a;\n"
                "  if (sharp > 0.0) { vec2 d = 1.0 / vec2(textureSize(tex, 0));\n"
                "    vec3 n = texture(tex, uv + vec2(d.x, 0.0)).rgb + texture(tex, uv - vec2(d.x, 0.0)).rgb\n"
                "      + texture(tex, uv + vec2(0.0, d.y)).rgb + texture(tex, uv - vec2(0.0, d.y)).rgb;\n"
                "    t.rgb = clamp(t.rgb + sharp * (t.rgb - 0.25 * n), 0.0, 1.0); }\n"
                "  if (raw && (mode != 1 || a >= 1.0)) { c = vec4(t.rgb * a, a); return; }\n"
                "  if (a <= 0.0) { c = vec4(0.0); return; }\n"
                "  vec3 l = raw ? mix(t.rgb / 12.92, pow((t.rgb + 0.055) / 1.055, vec3(2.4)), step(0.04045, t.rgb)) : t.rgb;\n"
                "  if (mode == 1) l /= a;\n"
                "  l = clamp(l, 0.0, 1.0);\n"
                "  vec3 e = mix(l * 12.92, 1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, l));\n"
                "  c = vec4(e * a, a); }");
            program = glCreateProgram();
            glAttachShader(program, vs);
            glAttachShader(program, fs);
            glLinkProgram(program);
            uPos = glGetUniformLocation(program, "pos");
            uUv = glGetUniformLocation(program, "rect");
            uMode = glGetUniformLocation(program, "mode");
            uRaw = glGetUniformLocation(program, "raw");
            uSharp = glGetUniformLocation(program, "sharp");
            glGenVertexArrays(1, &vao);
            glGenSamplers(1, &sampler);
            glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            const char *ext = (const char *)glGetString(GL_EXTENSIONS);
            canReadRaw = ext && strstr(ext, "GL_EXT_texture_sRGB_decode");
            if (canReadRaw) glSamplerParameteri(sampler, GL_TEXTURE_SRGB_DECODE_EXT, GL_SKIP_DECODE_EXT);
            LOG("reading sRGB undecoded: %d", canReadRaw);
        }
        if (!eye[0]) {
            w = width;
            h = height;
            for (XrSwapchain &e : eye) e = makeHuaweiSwapchain(w, h);
            initModels();
        }
    }

    void draw(const XrSwapchainSubImage &sub, XrCompositionLayerFlags flags, const XrVector4f pos[4], float sharp = 0) {
        auto *sc = (Swapchain *)sub.swapchain;
        if (sc->released < 0 || sc->info.arraySize != 1) return;
        if (sc->fence[sc->released]) glWaitSync(sc->fence[sc->released], 0, GL_TIMEOUT_IGNORED);
        glBindTexture(GL_TEXTURE_2D, sc->tex[sc->released]);
        glUniform4fv(uPos, 4, &pos[0].x);
        float tw = sc->info.width, th = sc->info.height;
        const XrRect2Di &r = sub.imageRect;
        glUniform4f(uUv, r.offset.x / tw, r.offset.y / th, r.extent.width / tw, r.extent.height / th);
        glUniform1i(uMode, !(flags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT) ? 0
                           : flags & XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT ? 2 : 1);
        const bool raw = canReadRaw && sc->info.format == GL_SRGB8_ALPHA8;
        glUniform1i(uRaw, raw);
        glUniform1f(uSharp, raw ? sharp : 0);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    // views: current eye poses in base space, which every layer is drawn for.
    void run(RtScope &rt, const XrFrameEndInfo *fi, XrSpace base, XrCompositionLayerProjectionView views[2]) {
        XrPosef hand[2];
        bool visible[2] = {};
        const bool video = nowNs() - g_lastVideoImage < 1000000000;
        phone = g_phone;
        for (int k = 0; k < 2 && !video; k++) {
            XrPosef aim, grip;
            visible[k] = locateHand(g_aimActions, k, base, fi->displayTime, &aim);
            static int n[2];
            bool log = n[k]++ % 300 == 0;
            if (!visible[k]) {
                if (log) LOG("hand %d not tracked", k);
                continue;
            }
            hand[k] = compose(aim, phone ? kPhoneInAim : g_3dof ? kCf20InAim : kModelInAim);
            if (log && locateHand(g_gripActions, k, base, fi->displayTime, &grip)) {
                XrPosef d = compose(inverse(aim), grip);
                LOG("hand %d aim pos %.3f %.3f %.3f rot %.3f %.3f %.3f %.3f | grip in aim %.3f %.3f %.3f rot %.3f %.3f %.3f %.3f",
                    k, aim.position.x, aim.position.y, aim.position.z, aim.orientation.x, aim.orientation.y,
                    aim.orientation.z, aim.orientation.w, d.position.x, d.position.y, d.position.z, d.orientation.x,
                    d.orientation.y, d.orientation.z, d.orientation.w);
            }
        }
        // Some layers are hidden: Steam Link's own room behind the video, and without foveation the video's outer part
        // behind its centre, which then covers the whole view. Drawing them took the GPU 4 ms a frame.
        uint32_t first = 0;
        const auto opaque = [&](uint32_t i) {
            const auto *l = fi->layers[i];
            return l && l->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION &&
                           !(l->layerFlags & XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT)
                       ? (const XrCompositionLayerProjection *)l : nullptr;
        };
        for (uint32_t i = 1; i < fi->layerCount; i++) {
            const auto *under = opaque(i - 1), *over = opaque(i);
            if (first == i - 1 && under && over && !memcmp(&under->views[0].pose, &over->views[0].pose, sizeof(XrPosef) + sizeof(XrFovf)) &&
                !memcmp(&under->views[1].pose, &over->views[1].pose, sizeof(XrPosef) + sizeof(XrFovf)) &&
                ((Swapchain *)over->views[0].subImage.swapchain)->released >= 0 &&
                ((Swapchain *)over->views[1].subImage.swapchain)->released >= 0)
                first = i;
        }
        static uint32_t was;
        if (first != was) LOG("drawing starts at layer %u", was = first);
        for (int e = 0; e < 2; e++) {
            fillImage(rt, eye[e], [&](GLuint image) {
                GLuint &fbo = targets[image];
                if (fbo) glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                else {
                    LOG("eye %d draws to a new image %u", e, image);
                    glGenFramebuffers(1, &fbo);
                    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, image, 0);
                    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
                }
                glDisable(GL_SCISSOR_TEST);
                glDisable(GL_DEPTH_TEST);
                glDisable(GL_CULL_FACE);
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                glViewport(0, 0, w, h);
                glClearColor(0, 0, 0, 1);
                glClearDepthf(1);
                glDepthMask(GL_TRUE);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                glUseProgram(program);
                glBindVertexArray(vao);
                glActiveTexture(GL_TEXTURE0);
                glBindSampler(0, sampler);
                for (uint32_t i = first; i < fi->layerCount; i++) {
                    if (!fi->layers[i]) continue;
                    const XrFovf &f = views[e].fov;
                    const float l = tanf(f.angleLeft), r = tanf(f.angleRight), u = tanf(f.angleUp), d = tanf(f.angleDown);
                    auto clip = [&](const XrVector3f &p) {
                        return XrVector4f{(2 * p.x + (r + l) * p.z) / (r - l), (2 * p.y + (u + d) * p.z) / (u - d), 0, -p.z};
                    };
                    XrVector4f pos[4];
                    if (fi->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                        // Huawei shows the image as is, so turn it from the head pose it was rendered at to the current one.
                        auto *pl = (const XrCompositionLayerProjection *)fi->layers[i];
                        const XrCompositionLayerProjectionView &v = pl->views[e];
                        XrQuaternionf q = mul(inverse(views[e].pose).orientation, v.pose.orientation);
                        for (int k = 0; k < 4; k++)
                            pos[k] = clip(rotate(q, {tanf(k & 1 ? v.fov.angleRight : v.fov.angleLeft),
                                                     tanf(k >> 1 ? v.fov.angleUp : v.fov.angleDown), -1}));
                        // Only the middle view: all of the video would cost more GPU time than there is. The video's
                        // layers have one size, unlike Steam Link's own over them.
                        const auto *base = video ? opaque(first) : nullptr;
                        const bool sharp = base && i > first && v.subImage.imageRect.extent.width == base->views[e].subImage.imageRect.extent.width;
                        draw(v.subImage, pl->layerFlags, pos, sharp ? kSharpness : 0);
                    } else if (fi->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                        auto *q = (const XrCompositionLayerQuad *)fi->layers[i];
                        if (q->eyeVisibility == (e ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT)) continue;
                        XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
                        loc.pose.orientation.w = 1;
                        XrSpace qs = realSpace(q->space);
                        if (qs && qs != base) REAL(xrLocateSpace)(qs, base, fi->displayTime, &loc);
                        XrPosef m = compose(inverse(views[e].pose), compose(loc.pose, q->pose));
                        for (int k = 0; k < 4; k++)
                            pos[k] = clip(apply(m, {q->size.width * ((k & 1) - 0.5f), q->size.height * ((k >> 1) - 0.5f), 0}));
                        draw(q->subImage, q->layerFlags, pos);
                    }
                }
                drawModels(views[e], hand, visible);
                const GLenum unused = GL_DEPTH_ATTACHMENT;  // spares the GPU writing it out to memory
                glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &unused);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
            });
            views[e].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            views[e].next = nullptr;
            views[e].subImage = {eye[e], {{0, 0}, {w, h}}, 0};
        }
    }
} g_comp;

bool g_frameBegun;

// ---------------------------------------------------------------- input
const char *kHuawei = "/interaction_profiles/huawei/6dof_controller";
const char *kHuawei3Dof = "/interaction_profiles/huawei/controller";  // the CF20
const char *kTouch = "/interaction_profiles/oculus/touch_controller";
// Has the same controls. The CF20 goes by it, so that build.sh can give it a SteamVR model of its own.
const char *kTouchPro = "/interaction_profiles/facebook/touch_controller_pro";
// And the phone by this one, for its own model. Both are read through the bindings suggested for Touch.
const char *kTouchPlus = "/interaction_profiles/meta/touch_controller_plus";

std::string pathString(XrPath p) {
    char buf[XR_MAX_PATH_LENGTH] = "";
    uint32_t n = 0;
    if (p) REAL(xrPathToString)(g_instance, p, sizeof(buf), &n, buf);
    return buf;
}

}  // namespace

// ================================================================ exported OpenXR API
#define PASS(fn, params, args) \
    EXPORT XrResult XRAPI_CALL fn params { return REAL(fn) args; }
#define PASS_INPUT(fn, params, args) \
    EXPORT XrResult XRAPI_CALL fn params { std::lock_guard<std::mutex> lock(g_inputLock); return REAL(fn) args; }

PASS(xrGetInstanceProperties, (XrInstance i, XrInstanceProperties *p), (i, p))
PASS(xrResultToString, (XrInstance i, XrResult v, char b[XR_MAX_RESULT_STRING_SIZE]), (i, v, b))
PASS(xrGetSystem, (XrInstance i, const XrSystemGetInfo *g, XrSystemId *s), (i, g, s))
PASS(xrGetSystemProperties, (XrInstance i, XrSystemId s, XrSystemProperties *p), (i, s, p))
PASS(xrEnumerateViewConfigurationViews,
     (XrInstance i, XrSystemId s, XrViewConfigurationType t, uint32_t c, uint32_t *n, XrViewConfigurationView *v),
     (i, s, t, c, n, v))
PASS(xrStringToPath, (XrInstance i, const char *s, XrPath *p), (i, s, p))
PASS(xrPathToString, (XrInstance i, XrPath p, uint32_t c, uint32_t *n, char *b), (i, p, c, n, b))
PASS(xrCreateActionSet, (XrInstance i, const XrActionSetCreateInfo *c, XrActionSet *a), (i, c, a))
PASS(xrDestroyActionSet, (XrActionSet a), (a))
PASS(xrCreateAction, (XrActionSet s, const XrActionCreateInfo *c, XrAction *a), (s, c, a))
PASS(xrDestroyAction, (XrAction a), (a))
PASS(xrAttachSessionActionSets, (XrSession s, const XrSessionActionSetsAttachInfo *i), (s, i))
PASS(xrRequestExitSession, (XrSession s), (s))

// Vibration commands share the controllers' radio with their motion data. A game that sends one every frame, about
// 100 a second, crowds that out and both controllers are lost for seconds. So each hand gets a few at once and then
// 10 a second; what is asked for in between is merged into the next one.
constexpr int64_t kVibrationGap = 100000000;
struct Vibration {
    XrHapticActionInfo info;
    XrHapticVibration next;  // the merged command
    int merged;              // how many requests are in it, 0 for none
    int64_t asked, slot, end;
};
static std::map<XrPath, Vibration> g_vibration;  // by hand, under g_inputLock

static void sendVibration(XrSession s, Vibration &v) {
    const int64_t now = nowNs();
    if (!v.merged || v.slot > now + 3 * kVibrationGap) return;
    // Still being asked for every frame: bridge the time to the next command.
    if (v.merged > 1 && now - v.asked < 40000000) v.next.duration = std::max<XrDuration>(v.next.duration, kVibrationGap * 5 / 4);
    REAL(xrApplyHapticFeedback)(s, &v.info, (const XrHapticBaseHeader *)&v.next);
    v.slot = std::max(v.slot, now) + kVibrationGap;
    v.end = now + v.next.duration;
    v.merged = 0;
}

EXPORT XrResult XRAPI_CALL xrStopHapticFeedback(XrSession s, const XrHapticActionInfo *i) {
    std::lock_guard<std::mutex> l(g_inputLock);
    Vibration &v = g_vibration[i->subactionPath];
    if (v.end - nowNs() < 2 * kVibrationGap) return XR_SUCCESS;  // ends by itself about as soon
    v.end = 0;
    return REAL(xrStopHapticFeedback)(s, i);
}

EXPORT XrResult XRAPI_CALL xrApplyHapticFeedback(XrSession s, const XrHapticActionInfo *i, const XrHapticBaseHeader *h) {
    XrHapticVibration want = *(const XrHapticVibration *)h;  // the only kind without extensions
    if (want.amplitude <= 0) return xrStopHapticFeedback(s, i);
    if (want.duration == XR_MIN_HAPTIC_DURATION) want.duration = 20000000;
    std::lock_guard<std::mutex> l(g_inputLock);
    Vibration &v = g_vibration[i->subactionPath];
    if (v.merged) {
        want.amplitude = std::max(want.amplitude, v.next.amplitude);
        want.duration = std::max(want.duration, v.next.duration);
    }
    v.info = *i;
    v.next = want;
    v.merged++;
    v.asked = nowNs();
    sendVibration(s, v);
    return XR_SUCCESS;
}

// The CF20's touchpad stands in for a stick that rests wherever the finger lands: a swipe to the left starts on the
// right half, so the finger's place itself would first push the stick right. Huawei's guide says that clicking the pad
// confirms. In SteamVR the trigger does, so a click in the pad's middle also pulls that, and one nearer the edge
// presses A. Both are a stick click. A phone has no trigger, so a tap with one finger only pulls the trigger, and one
// with two is only the stick click, which SteamVR's desktop takes as the right mouse button.
struct {
    bool touched, clicked, middle;
    XrVector2f start, stick;
    bool left, right, pending;  // the trigger, the stick click (right button on SteamVR's desktop), and see updatePad
    bool back;  // the phone's swipe to the left while still down, see updateBack
    int64_t since, until;
} g_pad;
jclass g_tapClass;  // TouchTap.java
jfieldID g_tapFingers, g_tapSwiped;
jmethodID g_tapBattery;
static void updatePad(XrSession s) {  // with g_inputLock held
    XrActionStateGetInfo g{XR_TYPE_ACTION_STATE_GET_INFO};
    REAL(xrStringToPath)(g_instance, "/user/hand/right", &g.subactionPath);
    float at[2];
    bool active[2] = {}, click = false;
    for (int k = 0; k < 2; k++)
        for (XrAction a : k ? g_padY : g_padX) {
            XrActionStateFloat v{XR_TYPE_ACTION_STATE_FLOAT};
            g.action = a;
            if (XR_FAILED(REAL(xrGetActionStateFloat)(s, &g, &v)) || !v.isActive) continue;
            at[k] = v.currentState;
            active[k] = true;
        }
    if (!active[0] || !active[1]) { g_pad = {}; return; }
    for (XrAction a : g_padClick) {
        XrActionStateBoolean v{XR_TYPE_ACTION_STATE_BOOLEAN};
        g.action = a;
        click |= XR_SUCCEEDED(REAL(xrGetActionStateBoolean)(s, &g, &v)) && v.isActive && v.currentState;
    }
    const float reach = hypotf(at[0], at[1]);
    const bool touched = reach < 1.3f;  // it reports the corner -1, -1 while it is not touched
    // A phone has no trigger and Huawei's phone mode sends a tap as a pad click, wherever it is: all of those pull it.
    const bool pressed = click && !g_pad.clicked;
    if (pressed) g_pad.middle = g_phone || reach < 0.6f;
    g_pad.clicked = click;
    if (g_phone) {
        // One finger is the left button, two are the right one. The second may land a little after the first, so it
        // is decided 80 ms later, or on release, and then held for at least 100 ms.
        const int64_t now = nowNs();
        if (pressed) g_pad.since = now, g_pad.pending = true, g_pad.until = 0, g_pad.left = g_pad.right = false;
        if (g_pad.pending && (now - g_pad.since > 80000000 || !click)) {
            JNIEnv *env = nullptr;
            attachThread();
            const bool two = g_tapClass && g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_OK &&
                             env->GetStaticIntField(g_tapClass, g_tapFingers) > 1;
            g_pad.pending = false;
            g_pad.until = now + 100000000;
            g_pad.left = !two;
            LOG("phone tap: %d finger(s)", two ? 2 : 1);
            g_pad.right = two;
        }
        if (!g_pad.pending && !click && now >= g_pad.until) g_pad.left = g_pad.right = false;
        JNIEnv *env = nullptr;
        attachThread();
        const bool back = g_tapClass && g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_OK &&
                          env->GetStaticBooleanField(g_tapClass, g_tapSwiped);
        if (back && !g_pad.back) LOG("phone swiped left");
        g_pad.back = back;
        if (back) g_pad.left = g_pad.right = g_pad.pending = false;  // not a tap, and it does not scroll
    } else {
        g_pad.left = click && g_pad.middle;
    }
    if (touched && !g_pad.touched) g_pad.start = {at[0], at[1]};
    g_pad.touched = touched;
    g_pad.stick = {0, 0};
    if (!touched || g_pad.back) return;
    constexpr float dead = 0.12f, full = 0.6f;
    const float x = at[0] - g_pad.start.x, y = at[1] - g_pad.start.y, moved = hypotf(x, y);
    if (moved > full) g_pad.start = {at[0] - x * full / moved, at[1] - y * full / moved};  // follows, so turning back acts at once
    if (moved > dead) {
        const float k = std::min(1.f, (moved - dead) / (full - dead)) / moved;
        g_pad.stick = {-x * k, y * k};  // its y grows towards the user; a page follows the finger, against the stick
    }
}

// Huawei's reading of a controller's battery in percent, -1 if unknown. Number 0 is the right hand's, as is the CF20, and 1 the left.
static int controllerBattery(int number) {
    static void *lib = dlopen("libvrsdk.so", RTLD_NOW | RTLD_NOLOAD);
    static auto manager = (void *(*)())dlsym(lib, "_ZN15ScheduleManager11getInstanceEv");
    static auto read = (int (*)(void *, int))dlsym(lib, "_ZN15ScheduleManager25GetControllerBatteryLevelEi");
    const int level = lib && manager && read ? read(manager(), number) : -1;
    return level >= 0 && level <= 100 ? level : -1;
}

// The controller's battery in percent, the phone's own in phone control, -1 if unknown. Steam Link does not send it, so
// the model in SteamVR shows it by touches that neither can sense: B for known, thumb rest for above a third and A for
// above two thirds.
static int batteryLevel() {
    static int level = -1;
    static int64_t next;
    static bool phone;
    if (nowNs() < next && phone == g_phone) return level;
    next = nowNs() + 10000000000;
    if (phone != g_phone) level = -1;
    phone = g_phone;
    if (phone) {
        JNIEnv *env = nullptr;
        attachThread();
        if (g_tapClass && g_vm->GetEnv((void **)&env, JNI_VERSION_1_6) == JNI_OK)
            level = env->CallStaticIntMethod(g_tapClass, g_tapBattery);
        LOG("phone battery %d", level);
        return level;
    }
    level = controllerBattery(0);
    LOG("controller battery %d", level);
    return level;
}

// Holding the CF20's back button opens SteamVR's menu, by way of the left controller's menu button, the only one Steam
// Link has for it. So it is only known on release that it was a short press, which is B.
struct {
    int64_t since;  // 0 while up
    bool held;
    int64_t bUntil, menuUntil;
} g_back;
static void updateBack(XrSession s) {  // with g_inputLock held
    XrActionStateGetInfo g{XR_TYPE_ACTION_STATE_GET_INFO};
    REAL(xrStringToPath)(g_instance, "/user/hand/right", &g.subactionPath);
    bool down = false;
    for (XrAction a : g_backB) {
        XrActionStateBoolean v{XR_TYPE_ACTION_STATE_BOOLEAN};
        g.action = a;
        down |= XR_SUCCEEDED(REAL(xrGetActionStateBoolean)(s, &g, &v)) && v.isActive && v.currentState;
    }
    const int64_t now = nowNs(), press = 120000000;
    if (down && !g_back.since) g_back.since = now;
    if (down && !g_back.held && now - g_back.since > 500000000) {
        g_back.held = true;
        g_back.menuUntil = now + press;
        LOG("back held: SteamVR's menu");
    }
    if (!down && g_back.since) {
        if (!g_back.held) g_back.bUntil = now + press;
        g_back.since = 0;
        g_back.held = false;
    }
    // The phone's swipe to the left, held, is SteamVR's menu too.
    static int64_t swiped;
    static bool opened;
    if (!g_pad.back) swiped = 0, opened = false;
    else if (!swiped) swiped = now;
    else if (!opened && now - swiped > 500000000) {
        opened = true;
        g_back.menuUntil = now + press;
        LOG("swipe held: SteamVR's menu");
    }
}

// The status bar's battery icons in SteamVR come from our SteamVR driver (driver/battery.cpp), because Steam Link does
// not pass the controllers' batteries on. It hears this broadcast, left and right in percent, -1 if unknown, then the
// kind of controller, as SteamVR by itself keeps the model it saw first: 0 6DoF, 1 CF20, 2 phone.
static void sendBattery() {  // with g_inputLock held
    static int64_t next;
    static int kind = -1;
    const int now = !g_3dof ? 0 : g_phone ? 2 : 1;
    if (nowNs() < next && kind == now) return;
    kind = now;
    next = nowNs() + 10000000000;
    const int left = g_3dof ? -1 : controllerBattery(1), right = g_3dof ? batteryLevel() : controllerBattery(0);
    static const int sock = [] {
        const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), on = 1;
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
        return fd;
    }();
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(47801);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    char packet[32];
    const int n = snprintf(packet, sizeof packet, "HVRB1 %d %d %d", left, right, kind);
    const bool sent = sendto(sock, packet, n, MSG_DONTWAIT, (const sockaddr *)&to, sizeof to) == n;
    static int shown[2] = {-2, -2};
    if (left != shown[0] || right != shown[1]) LOG("battery for SteamVR: left %d right %d sent %d", left, right, sent);
    shown[0] = left, shown[1] = right;
}

EXPORT XrResult XRAPI_CALL xrSyncActions(XrSession s, const XrActionsSyncInfo *i) {
    std::lock_guard<std::mutex> l(g_inputLock);
    deliverReports();
    for (auto &v : g_vibration) sendVibration(s, v.second);
    t_syncing = true;
    XrResult r = REAL(xrSyncActions)(s, i);
    t_syncing = false;
    if (g_3dof) {
        updatePhoneInput();
        updatePad(s);
        updateBack(s);
    }
    sendBattery();
    return r;
}

EXPORT XrResult XRAPI_CALL xrGetActionStateBoolean(XrSession s, const XrActionStateGetInfo *g, XrActionStateBoolean *o) {
    std::lock_guard<std::mutex> l(g_inputLock);
    XrResult r = REAL(xrGetActionStateBoolean)(s, g, o);
    if (XR_SUCCEEDED(r) && o->currentState && g_padA.count(g->action)) o->currentState = !g_pad.middle;
    if (g_phone && XR_SUCCEEDED(r) && g_stickClick.count(g->action)) o->currentState = g_pad.right;
    if (g_phone && XR_SUCCEEDED(r) && g_pad.left && g_trigger.count(g->action)) o->currentState = XR_TRUE;
    if (g_3dof && g_backB.count(g->action)) o->currentState = nowNs() < g_back.bUntil;
    static XrPath right = [] { XrPath p = 0; REAL(xrStringToPath)(g_instance, "/user/hand/right", &p); return p; }();
    auto battery = g_batteryAbove.find(g->action);
    if (g_3dof && battery != g_batteryAbove.end() && g->subactionPath == right) {
        o->isActive = XR_TRUE;
        o->currentState = batteryLevel() > battery->second;
        return XR_SUCCESS;
    }
    if (g_3dof && g_menu.count(g->action)) {  // there is no left controller to read it from
        o->isActive = XR_TRUE;
        o->currentState = nowNs() < g_back.menuUntil;
        return XR_SUCCESS;
    }
    return r;
}

// The 6DoF controllers' sticks do not return to zero, and their up/down axis is inverted.
constexpr float kStickDeadZone = 0.16f;
EXPORT XrResult XRAPI_CALL xrGetActionStateFloat(XrSession s, const XrActionStateGetInfo *g, XrActionStateFloat *o) {
    std::lock_guard<std::mutex> l(g_inputLock);
    XrResult r = REAL(xrGetActionStateFloat)(s, g, o);
    if (g_3dof) {
        if (XR_FAILED(r) || !o->isActive) return r;
        if (g_padX.count(g->action)) o->currentState = g_pad.stick.x;
        if (g_padY.count(g->action)) o->currentState = g_pad.stick.y;
        if (g_trigger.count(g->action) && g_pad.left) o->currentState = 1;
        return r;
    }
    if (XR_FAILED(r) || !g->action || (g->action != g_stickX && g->action != g_stickY)) return r;
    XrActionStateGetInfo other = *g;
    other.action = g->action == g_stickX ? g_stickY : g_stickX;
    XrActionStateFloat v{XR_TYPE_ACTION_STATE_FLOAT};
    REAL(xrGetActionStateFloat)(s, &other, &v);
    const float reach = hypotf(o->currentState, v.currentState);
    if (reach <= kStickDeadZone) o->currentState = 0;
    else o->currentState *= std::min(1.f, (reach - kStickDeadZone) / (1 - kStickDeadZone)) / reach;
    if (g->action == g_stickY) o->currentState = -o->currentState;
    return r;
}

// Huawei reports pose actions inactive while still tracking them.
EXPORT XrResult XRAPI_CALL xrGetActionStatePose(XrSession s, const XrActionStateGetInfo *g, XrActionStatePose *o) {
    std::lock_guard<std::mutex> l(g_inputLock);
    XrResult r = REAL(xrGetActionStatePose)(s, g, o);
    if (XR_SUCCEEDED(r)) o->isActive = XR_TRUE;
    return r;
}

EXPORT XrResult XRAPI_CALL xrSuggestInteractionProfileBindings(XrInstance i,
                                                               const XrInteractionProfileSuggestedBinding *s) {
    std::string profile = pathString(s->interactionProfile);
    LOG("app suggests %u bindings for %s", s->countSuggestedBindings, profile.c_str());
    if (profile != kTouch) return XR_SUCCESS;
    XrSystemGetInfo gi{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId id = 0;
    XrSystemProperties sys{XR_TYPE_SYSTEM_PROPERTIES};
    g_3dof = XR_SUCCEEDED(REAL(xrGetSystem)(i, &gi, &id)) && XR_SUCCEEDED(REAL(xrGetSystemProperties)(i, id, &sys)) &&
             !sys.trackingProperties.positionTracking;
    LOG("6DoF kit attached: %d", !g_3dof);
    // Huawei's runtime crashes when a second profile is suggested, so this decides for the 6DoF or the 3DoF controller.
    XrInteractionProfileSuggestedBinding out{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    REAL(xrStringToPath)(i, g_3dof ? kHuawei3Dof : kHuawei, &out.interactionProfile);
    // Huawei only reads the CF20 as the right hand's. See updatePad for its touchpad.
    static const std::map<std::string, const char *> cf20 = {
        {"thumbstick/x", "trackpad/x"}, {"thumbstick/y", "trackpad/y"}, {"thumbstick/click", "trackpad/click"},
        {"thumbstick/touch", "trackpad/touch"}, {"a/click", "trackpad/click"}, {"b/click", "back/click"},
        {"trigger/value", "trigger/value"}, {"aim/pose", "aim/pose"},
        {"grip/pose", "aim/pose"}};
    static const std::string right = "/user/hand/right/input/";
    std::vector<XrActionSuggestedBinding> ok;
    for (uint32_t k = 0; k < s->countSuggestedBindings; k++) {
        std::string p = pathString(s->suggestedBindings[k].binding);
        if (p == "/user/hand/right/input/b/touch") g_batteryAbove[s->suggestedBindings[k].action] = -1;
        if (p == "/user/hand/right/input/thumbrest/touch") g_batteryAbove[s->suggestedBindings[k].action] = 33;
        if (p == "/user/hand/right/input/a/touch") g_batteryAbove[s->suggestedBindings[k].action] = 66;
        if (p.find("/thumbrest/") != std::string::npos) continue;
        if (p.find("/aim/pose") != std::string::npos) g_aimActions.insert(s->suggestedBindings[k].action);
        if (p.find("/grip/pose") != std::string::npos) g_gripActions.insert(s->suggestedBindings[k].action);
        if (p.find("/thumbstick/x") != std::string::npos) g_stickX = s->suggestedBindings[k].action;
        if (p.find("/thumbstick/y") != std::string::npos) g_stickY = s->suggestedBindings[k].action;
        if (g_3dof) {
            if (p == "/user/hand/left/input/menu/click") g_menu.insert(s->suggestedBindings[k].action);
            auto to = p.compare(0, right.size(), right) ? cf20.end() : cf20.find(p.substr(right.size()));
            if (to == cf20.end()) continue;
            const XrAction action = s->suggestedBindings[k].action;
            if (!strcmp(to->second, "trackpad/x")) g_padX.insert(action);
            if (!strcmp(to->second, "trackpad/y")) g_padY.insert(action);
            if (!strcmp(to->second, "trackpad/click")) g_padClick.insert(action);
            if (to->first == "a/click") g_padA.insert(action);
            if (to->first == "thumbstick/click") g_stickClick.insert(action);
            if (to->first == "b/click") g_backB.insert(action);
            if (!strcmp(to->second, "trigger/value")) g_trigger.insert(action);
            p = right + to->second;
        }
        size_t at = p.find("/squeeze/");
        if (at != std::string::npos) p.replace(at, 9, "/grip/");
        if (p == "/user/hand/right/input/system/click") p = "/user/hand/right/input/home/click";
        XrActionSuggestedBinding b{s->suggestedBindings[k].action, XR_NULL_PATH};
        REAL(xrStringToPath)(i, p.c_str(), &b.binding);
        out.countSuggestedBindings = 1;  // probe one at a time: one bad path rejects the whole set
        out.suggestedBindings = &b;
        if (XR_SUCCEEDED(REAL(xrSuggestInteractionProfileBindings)(i, &out))) ok.push_back(b);
        else LOG("binding rejected: %s", p.c_str());
    }
    out.countSuggestedBindings = ok.size();
    out.suggestedBindings = ok.data();
    CHECK_LOG(REAL(xrSuggestInteractionProfileBindings)(i, &out));
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrCreateActionSpace(XrSession s, const XrActionSpaceCreateInfo *c, XrSpace *o) {
    XrResult r = REAL(xrCreateActionSpace)(s, c, o);
    std::string sub = pathString(c->subactionPath);
    int hand = sub == "/user/hand/left" ? 0 : sub == "/user/hand/right" ? 1 : -1;
    std::lock_guard<std::mutex> l(g_inputLock);
    if (XR_SUCCEEDED(r) && hand >= 0) g_poseSpaces.push_back({c->action, hand, *o});
    return r;
}

EXPORT XrResult XRAPI_CALL xrGetCurrentInteractionProfile(XrSession s, XrPath u, XrInteractionProfileState *o) {
    XrResult r = REAL(xrGetCurrentInteractionProfile)(s, u, o);
    if (XR_FAILED(r)) return r;
    const std::string p = pathString(o->interactionProfile);
    if (p == kHuawei) REAL(xrStringToPath)(g_instance, kTouch, &o->interactionProfile);
    if (p == kHuawei3Dof) REAL(xrStringToPath)(g_instance, g_phone ? kTouchPlus : kTouchPro, &o->interactionProfile);
    static std::string last;
    if (p != last) LOG("current profile %s, phone %d, reported as %s", p.c_str(), g_phone.load(), pathString(o->interactionProfile).c_str()), last = p;
    return r;
}

EXPORT XrResult XRAPI_CALL xrEnumerateInstanceExtensionProperties(const char *layer, uint32_t cap, uint32_t *n,
                                                                  XrExtensionProperties *p) {
    LOG("app enumerates extensions");
    static const char *names[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
                                  XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
                                  XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME,
                                  XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME};
    constexpr uint32_t count = 4;
    *n = count;
    if (!cap) return XR_SUCCESS;
    if (cap < count) return XR_ERROR_SIZE_INSUFFICIENT;
    for (uint32_t i = 0; i < count; i++) {
        strcpy(p[i].extensionName, names[i]);
        p[i].extensionVersion = 1;
    }
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrCreateInstance(const XrInstanceCreateInfo *ci, XrInstance *out) {
    auto *android = (const XrInstanceCreateInfoAndroidKHR *)ci->next;
    while (android && android->type != XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR)
        android = (const XrInstanceCreateInfoAndroidKHR *)android->next;
    if (!android) return XR_ERROR_VALIDATION_FAILURE;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) LOG("app enables %s", ci->enabledExtensionNames[i]);
    if (!g_hvr) {
        g_vm = (JavaVM *)android->applicationVM;
        loadHuaweiRuntime((JavaVM *)android->applicationVM, (jobject)android->applicationActivity);
        if (!dl_iterate_phdr(hookReports, nullptr)) LOG("libvrsdk.so is not loaded yet");
        g_hvr = dlopen("libopenxr_loader_hvr.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_hvr) { LOG("dlopen: %s", dlerror()); return XR_ERROR_RUNTIME_UNAVAILABLE; }
    }
    XrInstanceCreateInfoAndroidKHR a = *android;
    a.next = nullptr;
    static const char *ext[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
    XrInstanceCreateInfo c = *ci;
    c.next = &a;
    c.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    c.enabledApiLayerCount = 0;
    c.enabledExtensionCount = 2;
    c.enabledExtensionNames = ext;
    XrResult r = REAL(xrCreateInstance)(&c, out);
    LOG("xrCreateInstance -> %d", r);
    g_instance = *out;
    return r;
}

EXPORT XrResult XRAPI_CALL xrDestroyInstance(XrInstance i) { return REAL(xrDestroyInstance)(i); }

EXPORT XrResult XRAPI_CALL xrCreateSession(XrInstance i, const XrSessionCreateInfo *ci, XrSession *out) {
    XrGraphicsBindingOpenGLESAndroidKHR b = *(const XrGraphicsBindingOpenGLESAndroidKHR *)ci->next;
    if (!createRuntimeContext(b, &b.config)) return XR_ERROR_GRAPHICS_DEVICE_INVALID;
    b.next = nullptr;
    b.context = g_rtCtx;
    XrSessionCreateInfo c = *ci;
    c.next = &b;
    RtScope rt;
    XrResult r = REAL(xrCreateSession)(i, &c, out);
    LOG("xrCreateSession -> %d", r);
    if (XR_SUCCEEDED(r)) g_session = *out;
    return r;
}

EXPORT XrResult XRAPI_CALL xrDestroySession(XrSession s) {
    XrResult r;
    {
        RtScope rt;
        r = REAL(xrDestroySession)(s);
    }
    g_sessionBegun = false;
    eglDestroySurface(g_dpy, g_rtPbuf);
    eglDestroySurface(g_dpy, g_rtSurf);
    eglDestroyContext(g_dpy, g_rtCtx);
    g_rtCtx = EGL_NO_CONTEXT;
    g_session = XR_NULL_HANDLE;
    g_viewSpace = g_stageSpace = XR_NULL_HANDLE;
    g_blank = XR_NULL_HANDLE;
    g_comp = {};
    g_poseSpaces.clear();
    return r;
}

EXPORT XrResult XRAPI_CALL xrBeginSession(XrSession s, const XrSessionBeginInfo *bi) {
    RtScope rt;
    XrResult r = REAL(xrBeginSession)(s, bi);
    LOG("xrBeginSession -> %d", r);
    g_sessionBegun = XR_SUCCEEDED(r);
    return r;
}

EXPORT XrResult XRAPI_CALL xrEndSession(XrSession s) {
    RtScope rt;
    return REAL(xrEndSession)(s);
}

EXPORT XrResult XRAPI_CALL xrPollEvent(XrInstance i, XrEventDataBuffer *e) {
    RtScope keep(false);
    XrResult r = REAL(xrPollEvent)(i, e);
    if (r == XR_SUCCESS && e->type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
        LOG("session state %d", ((XrEventDataSessionStateChanged *)e)->state);
    return r;
}

EXPORT XrResult XRAPI_CALL xrEnumerateEnvironmentBlendModes(XrInstance, XrSystemId, XrViewConfigurationType,
                                                            uint32_t cap, uint32_t *n, XrEnvironmentBlendMode *m) {
    *n = 1;
    if (cap) m[0] = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;  // submitted as ALPHA_BLEND in xrEndFrame
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrCreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo *ci, XrSpace *out) {
    LOG("app reference space type %d", ci->referenceSpaceType);
    auto *s = new Space{ci->referenceSpaceType, ci->poseInReferenceSpace, XR_NULL_HANDLE};
    if (s->type == XR_REFERENCE_SPACE_TYPE_VIEW) s->real = makeReference(s->type, s->pose);
    std::lock_guard<std::mutex> l(g_spaceLock);
    g_spaces.insert(s);
    *out = (XrSpace)s;
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrDestroySpace(XrSpace space) {
    {
        std::lock_guard<std::mutex> l(g_spaceLock);
        auto it = g_spaces.find(reinterpret_cast<Space *>(space));
        if (it != g_spaces.end()) {
            Space *s = *it;
            g_spaces.erase(it);
            XrResult r = s->real ? REAL(xrDestroySpace)(s->real) : XR_SUCCESS;
            delete s;
            return r;
        }
    }
    return REAL(xrDestroySpace)(space);
}

EXPORT XrResult XRAPI_CALL xrGetReferenceSpaceBoundsRect(XrSession, XrReferenceSpaceType, XrExtent2Df *b) {
    *b = {0, 0};
    return XR_SPACE_BOUNDS_UNAVAILABLE;
}

static XrVector3f turnBetween(const XrQuaternionf &from, const XrQuaternionf &to) {  // small rotation vector
    XrQuaternionf q = mul(to, {-from.x, -from.y, -from.z, from.w});
    float k = q.w < 0 ? -2 : 2;
    return {q.x * k, q.y * k, q.z * k};
}

// Scales a fitted speed by how much of it the newest step still shows: all of it while steady or
// speeding up, none once stopped or turned back.
static void brake(XrVector3f &v, const XrVector3f &now) {
    const float vv = v.x * v.x + v.y * v.y + v.z * v.z;
    const float k = vv ? fminf(fmaxf(2 * (v.x * now.x + v.y * now.y + v.z * now.z) / vv - 1, 0), 1) : 0;
    v = {v.x * k, v.y * k, v.z * k};
}

// Huawei never reports speeds, and without them SteamVR cannot predict where the head and hands will
// be when its frame is shown. Fit them to the poses of the last 30 ms.
static void addVelocity(XrSpace a, XrSpace b, XrTime t, XrSpaceLocation *loc) {
    auto *v = (XrSpaceVelocity *)loc->next;
    if (!v || v->type != XR_TYPE_SPACE_VELOCITY) return;
    v->velocityFlags = 0;
    v->linearVelocity = v->angularVelocity = {0, 0, 0};
    static std::mutex m;
    static std::map<std::pair<XrSpace, XrSpace>, std::deque<std::pair<XrTime, XrPosef>>> history;
    std::lock_guard<std::mutex> l(m);
    auto &h = history[{a, b}];
    if ((loc->locationFlags & 3) != 3) return h.clear();
    if (!h.empty() && (t < h.back().first || t - h.back().first > 100000000)) h.clear();
    while (!h.empty() && t - h[0].first > 30000000) h.pop_front();
    const XrVector3f &x = loc->pose.position;
    if (!h.empty()) {
        // A controller the cameras lost drifts, then snaps back when found: move the history along, so
        // that the snap is not taken for a fast throw.
        const XrVector3f o = h.back().second.position;
        const XrVector3f d{x.x - o.x, x.y - o.y, x.z - o.z};
        const float limit = 0.04f + 8 * (t - h.back().first) / 1e9f;
        if (d.x * d.x + d.y * d.y + d.z * d.z > limit * limit)
            for (auto &p : h) p.second.position = {p.second.position.x + d.x, p.second.position.y + d.y, p.second.position.z + d.z};
    }
    h.push_back({t, loc->pose});
    if (t - h[0].first >= 10000000) {
        float mean = 0, var = 0;
        for (auto &p : h) mean += (p.first - t) / 1e9f / h.size();
        XrVector3f move{}, turn{};
        for (auto &p : h) {
            const float k = (p.first - t) / 1e9f - mean;
            const XrVector3f r = turnBetween(loc->pose.orientation, p.second.orientation), &o = p.second.position;
            var += k * k;
            move = {move.x + k * (o.x - x.x), move.y + k * (o.y - x.y), move.z + k * (o.z - x.z)};
            turn = {turn.x + k * r.x, turn.y + k * r.y, turn.z + k * r.z};
        }
        // XrSpaceVelocity is the measured speed, m/s and rad/s in the base space.
        v->linearVelocity = {move.x / var, move.y / var, move.z / var};
        v->angularVelocity = {turn.x / var, turn.y / var, turn.z / var};
        // For hands that standard is bent on purpose: SteamVR carries whatever speed it gets on over the whole
        // streaming delay. All of it looks like a spring on the controller, none of it makes the controller
        // trail the hand, so a hand reports half its speed up to 2 m/s and all of it from 3 m/s, where a swing
        // needs it (hit force). A hand held still reports none: the fit then only measures tracking noise, which
        // the delay would blow up into shaking. So the speed comes in gradually, from 0.05 to 0.3 m/s and from 0.3
        // to 1.5 rad/s. The fit also trails the hand by half its window, so while it brakes, its speed as of now is
        // judged from the newest step.
        if (isHand(a)) {
            for (auto p = h.rbegin(); p != h.rend(); ++p) {
                const float dt = (t - p->first) / 1e9f;
                if (dt < 0.008f) continue;
                const XrVector3f &o = p->second.position;
                brake(v->linearVelocity, {(x.x - o.x) / dt, (x.y - o.y) / dt, (x.z - o.z) / dt});
                const XrVector3f r = turnBetween(p->second.orientation, loc->pose.orientation);
                brake(v->angularVelocity, {r.x / dt, r.y / dt, r.z / dt});
                break;
            }
            XrVector3f &s = v->linearVelocity, &w = v->angularVelocity;
            const auto ramp = [](float x) { return fminf(fmaxf(x, 0), 1); };
            const float speed = sqrtf(s.x * s.x + s.y * s.y + s.z * s.z), turning = sqrtf(w.x * w.x + w.y * w.y + w.z * w.z);
            const float swing = 0.5f * ramp(speed - 2);
            const float g = 0.5f * ramp((speed - 0.05f) / 0.25f) + swing, a = 0.5f * ramp((turning - 0.3f) / 1.2f) + swing;
            s = {s.x * g, s.y * g, s.z * g};
            w = {w.x * a, w.y * a, w.z * a};
        }
        v->velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
    }
}

EXPORT XrResult XRAPI_CALL xrLocateSpace(XrSpace space, XrSpace base, XrTime t, XrSpaceLocation *loc) {
    XrSpace a = realSpace(space), b = realSpace(base);
    if (!a || !b) {
        loc->locationFlags = 0;
        loc->pose = {{0, 0, 0, 1}, {0, 0, 0}};
        return XR_SUCCESS;
    }
    std::lock_guard<std::mutex> l(g_inputLock);
    XrResult r = REAL(xrLocateSpace)(a, b, t, loc);
    const XrVector3f &x = loc->pose.position;
    if (g_3dof && XR_SUCCEEDED(r))
        for (const PoseSpace &p : g_poseSpaces)
            if (p.space == a) place3Dof(p.action, p.hand, b, t, loc);
    // A sleeping controller is reported as valid at the exact origin.
    if (XR_SUCCEEDED(r) && a != b && isHand(a) && !x.x && !x.y && !x.z) loc->locationFlags = 0;
    if (XR_SUCCEEDED(r)) addVelocity(a, b, t, loc);
    return r;
}

// Huawei ignores the space passed to xrLocateViews, so place the eyes from the VIEW space relation.
EXPORT XrResult XRAPI_CALL xrLocateViews(XrSession s, const XrViewLocateInfo *li, XrViewState *st, uint32_t cap,
                                         uint32_t *n, XrView *views) {
    XrViewLocateInfo c = *li;
    c.space = realSpace(li->space);
    if (!c.space || !g_viewSpace) {
        st->viewStateFlags = 0;
        *n = 2;
        return XR_SUCCESS;
    }
    XrResult r = REAL(xrLocateViews)(s, &c, st, cap, n, views);
    if (XR_FAILED(r) || cap < 2) return r;
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(REAL(xrLocateSpace)(g_viewSpace, c.space, li->displayTime, &head)) &&
        (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        for (int e = 0; e < 2; e++) {
            XrVector3f off = rotate(head.pose.orientation, {e ? 0.0315f : -0.0315f, 0, 0});
            views[e].pose.orientation = head.pose.orientation;
            views[e].pose.position = {head.pose.position.x + off.x, head.pose.position.y + off.y,
                                      head.pose.position.z + off.z};
        }
    }
    return r;
}

// Huawei only offers GL_RGBA8; its images are filled by a raw copy, so sRGB can be offered too.
EXPORT XrResult XRAPI_CALL xrEnumerateSwapchainFormats(XrSession, uint32_t cap, uint32_t *n, int64_t *f) {
    static const int64_t formats[] = {GL_SRGB8_ALPHA8, GL_RGBA8, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT16};
    *n = 4;
    if (!cap) return XR_SUCCESS;
    if (cap < *n) return XR_ERROR_SIZE_INSUFFICIENT;
    memcpy(f, formats, sizeof(formats));
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrCreateSwapchain(XrSession, const XrSwapchainCreateInfo *ci, XrSwapchain *out) {
    LOG("app swapchain %ux%u format 0x%llx array %u samples %u mips %u", ci->width, ci->height,
        (long long)ci->format, ci->arraySize, ci->sampleCount, ci->mipCount);
    auto *sc = new Swapchain{};
    sc->info = *ci;
    GLenum target = ci->arraySize > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    GLint prev = 0;
    glGetIntegerv(ci->arraySize > 1 ? GL_TEXTURE_BINDING_2D_ARRAY : GL_TEXTURE_BINDING_2D, &prev);
    glGenTextures(kImages, sc->tex);
    for (GLuint t : sc->tex) {
        glBindTexture(target, t);
        if (ci->arraySize > 1)
            glTexStorage3D(target, ci->mipCount, ci->format, ci->width, ci->height, ci->arraySize);
        else
            glTexStorage2D(target, ci->mipCount, ci->format, ci->width, ci->height);
    }
    glBindTexture(target, prev);
    glFlush();
    if (GLenum e = glGetError()) LOG("app texture gl error 0x%x", e);
    *out = (XrSwapchain)sc;
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrDestroySwapchain(XrSwapchain h) {
    auto *sc = (Swapchain *)h;
    glDeleteTextures(kImages, sc->tex);
    for (GLsync f : sc->fence)
        if (f) glDeleteSync(f);
    delete sc;
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrEnumerateSwapchainImages(XrSwapchain h, uint32_t cap, uint32_t *n,
                                                      XrSwapchainImageBaseHeader *images) {
    auto *sc = (Swapchain *)h;
    *n = kImages;
    if (!cap) return XR_SUCCESS;
    if (cap < kImages) return XR_ERROR_SIZE_INSUFFICIENT;
    auto *out = (XrSwapchainImageOpenGLESKHR *)images;
    for (uint32_t i = 0; i < kImages; i++) out[i].image = sc->tex[i];
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrAcquireSwapchainImage(XrSwapchain h, const XrSwapchainImageAcquireInfo *,
                                                   uint32_t *index) {
    auto *sc = (Swapchain *)h;
    *index = sc->acquired = sc->next;
    sc->next = (sc->next + 1) % kImages;
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrWaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo *) { return XR_SUCCESS; }

EXPORT XrResult XRAPI_CALL xrReleaseSwapchainImage(XrSwapchain h, const XrSwapchainImageReleaseInfo *) {
    auto *sc = (Swapchain *)h;
    GLsync &f = sc->fence[sc->acquired];
    if (f) glDeleteSync(f);
    f = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    sc->released = sc->acquired;
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrWaitFrame(XrSession s, const XrFrameWaitInfo *, XrFrameState *state) {
    createPendingSpaces();
    RtScope keep(false);
    XrFrameWaitInfo info{XR_TYPE_FRAME_WAIT_INFO};  // Huawei rejects a NULL info struct
    XrResult r = REAL(xrWaitFrame)(s, &info, state);
    g_displayTime = state->predictedDisplayTime;
    state->shouldRender = XR_TRUE;  // Huawei reports false while it is still displaying the app
    return r;
}

EXPORT XrResult XRAPI_CALL xrBeginFrame(XrSession s, const XrFrameBeginInfo *) {
    RtScope rt;
    XrFrameBeginInfo info{XR_TYPE_FRAME_BEGIN_INFO};
    XrResult r = REAL(xrBeginFrame)(s, &info);
    g_frameBegun = XR_SUCCEEDED(r);
    static int n;
    if (r != XR_SUCCESS && n++ < 20) LOG("xrBeginFrame -> %d", r);
    return XR_SUCCESS;
}

EXPORT XrResult XRAPI_CALL xrEndFrame(XrSession s, const XrFrameEndInfo *fi) {
    if (!g_frameBegun) return XR_SUCCESS;  // rendering an unbegun frame crashes libvrsdk
    g_frameBegun = false;
    RtScope rt;
    XrCompositionLayerProjection out{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrCompositionLayerProjectionView views[2] = {};
    int drawable = 0;
    for (uint32_t i = 0; i < fi->layerCount; i++) {
        if (!fi->layers[i]) continue;
        XrStructureType t = fi->layers[i]->type;
        if (t != XR_TYPE_COMPOSITION_LAYER_PROJECTION && t != XR_TYPE_COMPOSITION_LAYER_QUAD) {
            static std::set<int> dropped;
            if (dropped.insert(t).second) LOG("dropping layer type %d", t);
            continue;
        }
        drawable++;
    }
    if (drawable) {
        out.space = g_stageSpace;
        out.viewCount = 2;
        out.views = views;
        XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
        li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = g_displayTime;
        li.space = g_stageSpace;
        XrViewState st{XR_TYPE_VIEW_STATE};
        XrView v[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t n = 0;
        xrLocateViews(s, &li, &st, 2, &n, v);
        rt.current();  // the calls above may have rebound Huawei's context
        for (int e = 0; e < 2; e++) {
            views[e].pose = v[e].pose;
            views[e].fov = v[e].fov;
        }
        g_comp.init(kEyeSize, kEyeSize);
        g_comp.run(rt, fi, out.space, views);
    } else {
        blankLayer(rt, out, views);
    }
    auto *layer = (const XrCompositionLayerBaseHeader *)&out;
    XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
    end.displayTime = g_displayTime;
    end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;  // the only mode offered
    end.layerCount = 1;
    end.layers = &layer;
    XrResult r = REAL(xrEndFrame)(s, &end);
    static long frames;
    static int errors;
    if (frames++ < 10 || frames % 600 == 0 || (r != XR_SUCCESS && errors++ < 20))
        LOG("endFrame %ld -> %d app layers %u drawn %d", frames, r, fi->layerCount, drawable);
    return XR_SUCCESS;  // Huawei returns errors yet keeps presenting
}

static XrResult XRAPI_CALL convertTimespecToTime(XrInstance, const timespec *ts, XrTime *t) {
    *t = ts->tv_sec * 1000000000LL + ts->tv_nsec;  // Huawei's XrTime is CLOCK_MONOTONIC
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL convertTimeToTimespec(XrInstance, XrTime t, timespec *ts) {
    ts->tv_sec = t / 1000000000LL;
    ts->tv_nsec = t % 1000000000LL;
    return XR_SUCCESS;
}

// The PC refuses a headset that reports no refresh rate. The glasses' display has one fixed mode.
constexpr float kRefreshRate = 70;
static XrResult XRAPI_CALL enumerateRefreshRates(XrSession, uint32_t cap, uint32_t *n, float *rates) {
    *n = 1;
    if (cap) rates[0] = kRefreshRate;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL getRefreshRate(XrSession, float *rate) {
    *rate = kRefreshRate;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL requestRefreshRate(XrSession, float rate) {
    LOG("app requests %.1f Hz", rate);
    return rate == 0 || rate == kRefreshRate ? XR_SUCCESS : XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
}
static XrResult XRAPI_CALL initializeLoader(const XrLoaderInitInfoBaseHeaderKHR *) { return XR_SUCCESS; }

EXPORT XrResult XRAPI_CALL xrGetInstanceProcAddr(XrInstance i, const char *name, PFN_xrVoidFunction *fn) {
    LOG("gipa %s", name);
#define F(n)                                         \
    if (!strcmp(name, #n)) {                         \
        *fn = reinterpret_cast<PFN_xrVoidFunction>(n); \
        return XR_SUCCESS;                           \
    }
#define G(n, impl)                                      \
    if (!strcmp(name, n)) {                             \
        *fn = reinterpret_cast<PFN_xrVoidFunction>(impl); \
        return XR_SUCCESS;                              \
    }
    G("xrInitializeLoaderKHR", initializeLoader)
    G("xrEnumerateDisplayRefreshRatesFB", enumerateRefreshRates)
    G("xrGetDisplayRefreshRateFB", getRefreshRate)
    G("xrRequestDisplayRefreshRateFB", requestRefreshRate)
    G("xrConvertTimespecTimeToTimeKHR", convertTimespecToTime)
    G("xrConvertTimeToTimespecTimeKHR", convertTimeToTimespec)
    F(xrGetInstanceProcAddr) F(xrEnumerateInstanceExtensionProperties) F(xrCreateInstance)
    F(xrDestroyInstance) F(xrGetInstanceProperties) F(xrResultToString) F(xrGetSystem) F(xrGetSystemProperties)
    F(xrEnumerateViewConfigurationViews) F(xrStringToPath) F(xrPathToString) F(xrCreateActionSet)
    F(xrDestroyActionSet) F(xrCreateAction) F(xrDestroyAction) F(xrAttachSessionActionSets)
    F(xrCreateActionSpace) F(xrSyncActions) F(xrGetActionStateBoolean) F(xrGetActionStateFloat)
    F(xrGetActionStatePose) F(xrApplyHapticFeedback) F(xrStopHapticFeedback) F(xrRequestExitSession)
    F(xrSuggestInteractionProfileBindings) F(xrGetCurrentInteractionProfile) F(xrCreateSession)
    F(xrDestroySession) F(xrBeginSession) F(xrEndSession) F(xrPollEvent) F(xrEnumerateEnvironmentBlendModes)
    F(xrCreateReferenceSpace) F(xrDestroySpace) F(xrGetReferenceSpaceBoundsRect) F(xrLocateSpace)
    F(xrLocateViews) F(xrEnumerateSwapchainFormats) F(xrCreateSwapchain) F(xrDestroySwapchain)
    F(xrEnumerateSwapchainImages) F(xrAcquireSwapchainImage) F(xrWaitSwapchainImage)
    F(xrReleaseSwapchainImage) F(xrWaitFrame) F(xrBeginFrame) F(xrEndFrame)
    *fn = nullptr;
    XrResult r = XR_ERROR_FUNCTION_UNSUPPORTED;
    if (i && !strcmp(name, "xrGetOpenGLESGraphicsRequirementsKHR")) r = REAL(xrGetInstanceProcAddr)(i, name, fn);
    if (XR_FAILED(r)) LOG("app asked for unsupported %s", name);
    return r;
}

// ================================================================ activity entry

// Steam Link logs only to a private file; point its Log() imports at logcat instead.
static void appLogV(const char *fmt, va_list ap) { __android_log_vprint(ANDROID_LOG_ERROR, "SteamLinkVR", fmt, ap); }
static void appLog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    appLogV(fmt, ap);
    va_end(ap);
}
static void appLogLevel(int, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    appLogV(fmt, ap);
    va_end(ap);
}

// Steam Link only accepts an EGL config with exactly 16 depth bits, which this GPU lacks. Present
// Huawei's preferred config (24 depth, no stencil, no MSAA) as that one and hide the others.
static EGLBoolean appGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v) {
    EGLBoolean ok = eglGetConfigAttrib(d, c, attr, v);
    if (!ok || attr != EGL_DEPTH_SIZE) return ok;
    EGLint stencil = 0, samples = 0;
    eglGetConfigAttrib(d, c, EGL_STENCIL_SIZE, &stencil);
    eglGetConfigAttrib(d, c, EGL_SAMPLES, &samples);
    *v = *v == 24 && !stencil && !samples ? 16 : 0;
    return ok;
}

// The pointer shaders name a uniform "length", which Mali's compiler rejects as redeclaring the
// built-in. Rename every use that is not a call.
static void appShaderSource(GLuint shader, GLsizei n, const GLchar *const *src, const GLint *len) {
    std::string s;
    for (GLsizei i = 0; i < n; i++) len && len[i] >= 0 ? s.append(src[i], len[i]) : s.append(src[i]);
    auto word = [&](size_t i) { return i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '_'); };
    for (size_t p = 0; (p = s.find("length", p)) != std::string::npos; p += 6) {
        if ((p && word(p - 1)) || word(p + 6)) continue;
        size_t q = s.find_first_not_of(" \t", p + 6);
        if (q == std::string::npos || s[q] != '(') s.replace(p, 6, "u_leng");
    }
    const GLchar *c = s.c_str();
    glShaderSource(shader, 1, &c, nullptr);
}

// Huawei's HEVC decoder fails to configure at all when asked for low-latency mode by Android's name for it.
static void appFormatSetInt32(AMediaFormat *f, const char *name, int32_t v) {
    if (strcmp(name, "low-latency")) return AMediaFormat_setInt32(f, name, v);
    AMediaFormat_setInt32(f, "vendor.hisi-ext-low-latency-video-dec.video-scene-for-low-latency-req", 1);
    AMediaFormat_setInt32(f, "vendor.hisi-ext-low-latency-video-dec.video-scene-for-low-latency-rdy", -1);
    // Clocks the decoder for this many frames a second. Twice the display's 70, to finish each frame early.
    AMediaFormat_setInt32(f, "operating-rate", 140);
    LOG("asked for Huawei's low-latency decoding");
}

// That decoder gets at most 14 output buffers at streaming sizes and stalls with fewer than 10 of its own;
// each image held here takes one, plus one spare.
static media_status_t appNewImageReader(int32_t w, int32_t h, int32_t format, uint64_t usage, int32_t maxImages,
                                        AImageReader **out) {
    LOG("video image reader %dx%d format 0x%x usage 0x%llx images %d", w, h, format, (unsigned long long)usage, maxImages);
    return AImageReader_newWithUsage(w, h, format, usage, maxImages > 3 ? 3 : maxImages, out);
}

// Steam Link reserves an input buffer when a frame's first packet arrives and resets the stream if none is
// free. Huawei's decoder only has 4, so it gets buffers from this pool, and a thread feeds the decoder.
static struct InputPool {
    static constexpr size_t kCount = 16, kSize = 4 << 20;
    struct Frame { size_t index, size; uint64_t time; uint32_t flags; };
    std::vector<uint8_t> data[kCount];
    bool used[kCount] = {};
    size_t next = 0;
    std::deque<Frame> pending;
    std::mutex lock;       // everything above, and error/running
    std::mutex codecLock;  // held by the feeder while it owns one of the decoder's buffers
    std::condition_variable wake;
    std::thread feeder;
    ssize_t error = 0;
    bool running = false;

    void clear() {
        pending.clear();
        std::fill(used, used + kCount, false);
        error = 0;
    }
    void feed(AMediaCodec *codec) {
        if (setpriority(PRIO_PROCESS, 0, -10)) LOG("video feeder keeps its normal priority: %d", errno);  // Android's for video
        std::unique_lock<std::mutex> l(lock);
        for (;;) {
            wake.wait(l, [&] { return !running || (!pending.empty() && !error); });
            if (!running) return;
            l.unlock();
            {
                std::lock_guard<std::mutex> c(codecLock);
                ssize_t i = AMediaCodec_dequeueInputBuffer(codec, 4000);
                l.lock();
                if (i >= 0) {
                    size_t cap = 0;
                    uint8_t *to = AMediaCodec_getInputBuffer(codec, i, &cap);
                    Frame f = {};
                    if (!pending.empty()) {  // else flushed meanwhile
                        f = pending.front();
                        pending.pop_front();
                        used[f.index] = false;
                        if (to && f.size <= cap) memcpy(to, data[f.index].data(), f.size);
                        else { LOG("video frame of %zu bytes exceeds the decoder's %zu", f.size, cap); f.size = 0; }
                    }
                    if (media_status_t r = AMediaCodec_queueInputBuffer(codec, i, 0, f.size, f.time, f.flags)) error = r;
                } else if (i != AMEDIACODEC_INFO_TRY_AGAIN_LATER) {
                    error = i;
                }
                l.unlock();
            }
            std::this_thread::yield();
            l.lock();
        }
    }
    void stop() {
        {
            std::lock_guard<std::mutex> l(lock);
            running = false;
        }
        wake.notify_all();
        if (feeder.joinable()) feeder.join();
        clear();
    }
} g_input;

static media_status_t appCodecStart(AMediaCodec *c) {
    g_input.stop();
    media_status_t r = AMediaCodec_start(c);
    if (r) return r;
    for (auto &d : g_input.data) d.resize(InputPool::kSize);
    g_input.running = true;
    g_input.feeder = std::thread([c] { g_input.feed(c); });
    return r;
}
static media_status_t appCodecStop(AMediaCodec *c) {
    g_input.stop();
    return AMediaCodec_stop(c);
}
static media_status_t appCodecDelete(AMediaCodec *c) {
    g_input.stop();
    return AMediaCodec_delete(c);
}
static media_status_t appCodecFlush(AMediaCodec *c) {
    LOG("decoder flush");
    std::lock_guard<std::mutex> k(g_input.codecLock);
    std::lock_guard<std::mutex> l(g_input.lock);
    g_input.clear();
    return AMediaCodec_flush(c);
}
static ssize_t appDequeueInput(AMediaCodec *, int64_t) {
    std::lock_guard<std::mutex> l(g_input.lock);
    if (g_input.error) return g_input.error;
    for (size_t k = 0; k < InputPool::kCount; k++) {
        size_t i = (g_input.next + k) % InputPool::kCount;
        if (g_input.used[i]) continue;
        g_input.used[i] = true;
        g_input.next = i + 1;
        return i;
    }
    LOG("video input pool exhausted, %zu frames waiting", g_input.pending.size());
    return AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}
static uint8_t *appGetInput(AMediaCodec *, size_t i, size_t *size) {
    if (i >= InputPool::kCount || g_input.data[i].empty()) return nullptr;
    if (size) *size = InputPool::kSize;
    return g_input.data[i].data();
}
static media_status_t appQueueInput(AMediaCodec *, size_t i, off_t, size_t n, uint64_t time, uint32_t flags) {
    std::lock_guard<std::mutex> l(g_input.lock);
    if (i >= InputPool::kCount || n > InputPool::kSize) return AMEDIA_ERROR_INVALID_PARAMETER;
    if (!g_input.used[i]) return AMEDIA_OK;  // reserved before a flush: drop it, an error restarts the stream
    g_input.pending.push_back({i, n, time, flags});
    g_input.wake.notify_one();
    return AMEDIA_OK;
}

struct VideoImage { AImage *image; uint32_t info[4]; };  // Steam Link's HardwareBufferInfo
static void *g_videoQueue;  // its QSVLFrameServer; both are only used by the image callback
static void appEnqueueImage(void *queue, VideoImage *image) {
    static auto real = (void (*)(void *, VideoImage *))dlsym(
        dlopen("libvrlink_scene.so", RTLD_NOLOAD), "_ZN15QSVLFrameServer21EnqueueHardwareBufferEO18HardwareBufferInfo");
    g_videoQueue = queue;
    real(queue, image);
}

static media_status_t appAcquireImage(AImageReader *p, AImage **o) {
    // Once an image is left waiting, newer ones replace it without another callback and the picture freezes for
    // good. Steam Link drops the oldest of 6 queued images itself, but only 3 exist here (appNewImageReader). So
    // when it holds them all, give it a frame's time to release one, then drop its oldest.
    static auto takeOldest = (bool (*)(void *, VideoImage &, uint32_t))dlsym(
        dlopen("libvrlink_scene.so", RTLD_NOLOAD), "_ZN15QSVLFrameServer23ServeNextHardwareBufferER18HardwareBufferInfoj");
    media_status_t r = AImageReader_acquireLatestImage(p, o);
    for (int ms = 1; r == AMEDIA_IMGREADER_MAX_IMAGES_ACQUIRED && ms < 1000; ms++) {
        usleep(1000);
        VideoImage old{};
        if (ms >= 15 && g_videoQueue && takeOldest(g_videoQueue, old, 0)) AImage_delete(old.image);
        r = AImageReader_acquireLatestImage(p, o);
    }
    if (!r) g_lastVideoImage = nowNs();
    return r;
}
// Android prefers a low-latency Wi-Fi lock over keepWifiAwake's while the app is in front, and on a phone
// without that mode power saving then stays on. So Steam Link does not get to take its own.
static bool appWifiLock(void *, const void *) { return true; }
static bool appWifiUnlock(void *) { return true; }

// Steam Link aims to keep only 20 ms of sound in hand, and resumes with 50 ms after running out. Wi-Fi delay
// spikes empty that and the sound breaks up. Keeping more costs that much sound delay.
static void keepMoreSound(char *settings) {
    // In ms: resume after running out, then the most, least and aimed-for amount kept.
    const int32_t ours[] = {100, 80, 50, 60};
    int32_t was[4];
    memcpy(was, settings, sizeof was);
    memcpy(settings, ours, sizeof ours);
    LOG("sound kept in ms: %d %d %d %d -> %d %d %d %d", was[0], was[1], was[2], was[3], ours[0], ours[1], ours[2], ours[3]);
}
static void appInitJitterBuffer(void *audio, int rate) {
    static auto real = (void (*)(void *, int))dlsym(dlopen("libvrlink_scene.so", RTLD_NOLOAD),
                                                    "_ZN8SVLAudio16InitJitterBufferEi");
    keepMoreSound((char *)audio + 0xc61);
    real(audio, rate);
}
// The PC sends these settings too, about a second after the sound starts, and Steam Link then uses the PC's.
static bool appRemoteValue(void *self, int id, void *to, unsigned size) {
    static auto real = (bool (*)(void *, int, void *, unsigned))dlsym(
        dlopen("libvrlink_scene.so", RTLD_NOLOAD), "_ZN20ValueTransportSystem15BGetRemoteValueE16ValueTransportIDPvj");
    const bool got = real(self, id, to, size);
    if (got && id == 0x26 && size == 0x2f) keepMoreSound((char *)to + 3);
    return got;
}

// As on Quest, SteamVR shows and sets the headset's volume. Steam Link uses Android's system sounds stream for that.
// Quest has one volume, but here that stream is muted at 0 while the sound plays on the media one, so SteamVR showed 0.
static void appAudioManager(void *self) {
    static auto real = (void (*)(void *))dlsym(dlopen("libvrlink_scene.so", RTLD_NOLOAD),
                                               "_ZN26AndroidAudioManagerServiceC1Ev");
    real(self);
    int &stream = *(int *)self;  // the stream number its volume calls pass to Android
    LOG("volume follows stream %d, was %d", 3, stream);
    stream = 3;  // AudioManager.STREAM_MUSIC
}

// SteamVR's video link is IPv4 only. When the connection page finds the PC by an IPv6 address first, as happens
// on a direct hotspot, the PC accepts but no video follows ("Host not responding"). So it only gets IPv4.
static int appSocket(int family, int type, int protocol) {
    if (family != AF_INET6) return socket(family, type, protocol);
    errno = EAFNOSUPPORT;
    return -1;
}

// The PC's own hotspot at times stops delivering to a phone port that was in use shortly before. Steam Link's
// search (27036) and video link (10400) always use the same ones, so a reconnect found no PC or got no video.
// The PC answers to whatever port it is asked from.
static int appBind(int fd, const sockaddr *address, socklen_t size) {
    sockaddr_in any;
    if (address->sa_family == AF_INET) {
        any = *(const sockaddr_in *)address;
        if (any.sin_port == htons(27036) || any.sin_port == htons(10400)) {
            LOG("using a free port instead of %d", ntohs(any.sin_port));
            any.sin_port = 0;
            address = (const sockaddr *)&any;
        }
    }
    return bind(fd, address, size);
}

static int hookAppImports(dl_phdr_info *info, size_t, void *) {
    const bool page = info->dlpi_name && strstr(info->dlpi_name, "libshell_");  // the connection page
    if (!page && (!info->dlpi_name || !strstr(info->dlpi_name, "libvrlink_scene.so"))) return 0;
    const ElfW(Sym) *sym = nullptr;
    const char *str = nullptr;
    const ElfW(Rela) *rel = nullptr;
    size_t relSize = 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type != PT_DYNAMIC) continue;
        for (auto *d = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr); d->d_tag; d++) {
            if (d->d_tag == DT_SYMTAB) sym = (const ElfW(Sym) *)(info->dlpi_addr + d->d_un.d_ptr);
            if (d->d_tag == DT_STRTAB) str = (const char *)(info->dlpi_addr + d->d_un.d_ptr);
            if (d->d_tag == DT_JMPREL) rel = (const ElfW(Rela) *)(info->dlpi_addr + d->d_un.d_ptr);
            if (d->d_tag == DT_PLTRELSZ) relSize = d->d_un.d_val;
        }
    }
    int hooked = 0;
    for (size_t i = 0; sym && str && rel && i < relSize / sizeof(*rel); i++) {
        const char *name = str + sym[ELF64_R_SYM(rel[i].r_info)].st_name;
        void *to = page ? (!strcmp(name, "socket") ? (void *)appSocket : !strcmp(name, "bind") ? (void *)appBind : nullptr)
                   : !strcmp(name, "bind") ? (void *)appBind
                   : !strcmp(name, "_Z3LogPKcz") ? (void *)appLog
                   : !strcmp(name, "_Z3Log9ELogLevelPKcz") ? (void *)appLogLevel
                   : !strncmp(name, "_ZN8WifiLock4LockE", 18) ? (void *)appWifiLock
                   : !strcmp(name, "_ZN8WifiLock6UnlockEv") ? (void *)appWifiUnlock
                   : !strcmp(name, "_ZN8SVLAudio16InitJitterBufferEi") ? (void *)appInitJitterBuffer
                   : !strcmp(name, "_ZN20ValueTransportSystem15BGetRemoteValueE16ValueTransportIDPvj") ? (void *)appRemoteValue
                   : !strcmp(name, "_ZN26AndroidAudioManagerServiceC1Ev") ? (void *)appAudioManager
                   : !strcmp(name, "eglGetConfigAttrib") ? (void *)appGetConfigAttrib
                   : !strcmp(name, "glShaderSource") ? (void *)appShaderSource
                   : !strcmp(name, "AMediaFormat_setInt32") ? (void *)appFormatSetInt32
                   : !strcmp(name, "AImageReader_newWithUsage") ? (void *)appNewImageReader
                   : !strcmp(name, "AMediaCodec_dequeueInputBuffer") ? (void *)appDequeueInput
                   : !strcmp(name, "AMediaCodec_queueInputBuffer") ? (void *)appQueueInput
                   : !strcmp(name, "AMediaCodec_flush") ? (void *)appCodecFlush
                   : !strcmp(name, "AMediaCodec_getInputBuffer") ? (void *)appGetInput
                   : !strcmp(name, "AMediaCodec_start") ? (void *)appCodecStart
                   : !strcmp(name, "AMediaCodec_stop") ? (void *)appCodecStop
                   : !strcmp(name, "AMediaCodec_delete") ? (void *)appCodecDelete
                   : !strcmp(name, "_ZN15QSVLFrameServer21EnqueueHardwareBufferEO18HardwareBufferInfo") ? (void *)appEnqueueImage
                   : !strcmp(name, "AImageReader_acquireLatestImage") ? (void *)appAcquireImage : nullptr;
        if (!to) continue;
        auto *slot = (void **)(info->dlpi_addr + rel[i].r_offset);
        size_t page = sysconf(_SC_PAGESIZE);
        void *start = (void *)((uintptr_t)slot & ~(page - 1));
        if (mprotect(start, page, PROT_READ | PROT_WRITE)) continue;
        *slot = to;
        hooked++;
    }
    LOG("redirected %d %s imports", hooked, page ? "connection page" : "app");
    return 0;
}

// NativeActivity loads this library (android.app.lib_name). Steam Link sets up OpenXR before it
// handles any activity event, which would block the window Huawei's runtime needs; so the app is only
// started once the window exists, and the events it missed are replayed.
static struct Missed {
    bool started, resumed;
    int focus = -1;
    AInputQueue *input;
} g_missed;
static void (*g_appWindowDestroyed)(ANativeActivity *, ANativeWindow *);

static void startApp(ANativeActivity *a, ANativeWindow *w) {
    LOG("native window %p", w);
    g_window = w;
    void *app = dlopen("libvrlink_scene.so", RTLD_NOW);
    auto create = app ? (ANativeActivity_createFunc *)dlsym(app, "ANativeActivity_onCreate") : nullptr;
    if (!create) {
        LOG("cannot load libvrlink_scene.so: %s", dlerror());
        ANativeActivity_finish(a);
        return;
    }
    dl_iterate_phdr(hookAppImports, nullptr);
    *a->callbacks = {};
    create(a, nullptr, 0);
    ANativeActivityCallbacks *cb = a->callbacks;
    g_appWindowDestroyed = cb->onNativeWindowDestroyed;
    cb->onNativeWindowDestroyed = [](ANativeActivity *a, ANativeWindow *w) {
        LOG("native window destroyed");
        g_window = nullptr;
        if (g_appWindowDestroyed) g_appWindowDestroyed(a, w);
    };
    // Huawei's home screen stops this activity and takes its window, and Steam Link's stream does not come
    // back from that: the glasses stay black. So leave for good, and the next start connects afresh.
    cb->onStop = [](ANativeActivity *a) {
        LOG("stopped, closing so that the next start reconnects");
        a->env->CallVoidMethod(a->clazz, a->env->GetMethodID(a->env->GetObjectClass(a->clazz), "finish", "()V"));
        _exit(0);  // Steam Link cannot be started twice in one process
    };
    // These wait for the app thread, which itself waits for the UI thread during setup.
    std::thread([a, w, cb, m = g_missed] {
        if (m.started && cb->onStart) cb->onStart(a);
        if (m.resumed && cb->onResume) cb->onResume(a);
        if (m.input && cb->onInputQueueCreated) cb->onInputQueueCreated(a, m.input);
        if (cb->onNativeWindowCreated) cb->onNativeWindowCreated(a, w);
        if (m.focus >= 0 && cb->onWindowFocusChanged) cb->onWindowFocusChanged(a, m.focus);
    }).detach();
}

// The connection page is shown on its own exclusive display, so Huawei's own controller-pointer
// overlay never appears on it and nothing on it can be clicked by hand (confirmed live: no cursor
// appears on it or on any other 2D app, while the same controller ray works fine on Huawei's own
// VR home screen). So the one button on it is pressed here instead, directly on the page's own
// View, which needs no system input permission because it never goes through Android's input
// dispatcher at all.
static jobject g_acDecorView, g_acHandler, g_acSelf;  // global refs; g_acSelf is the Java AutoConnect

static void autoConnectCreated(JNIEnv *env, jobject thiz, jobject activity) {
    jclass actCls = env->GetObjectClass(activity);
    jstring name = (jstring)env->CallObjectMethod(
        env->CallObjectMethod(activity, env->GetMethodID(actCls, "getClass", "()Ljava/lang/Class;")),
        env->GetMethodID(env->FindClass("java/lang/Class"), "getName", "()Ljava/lang/String;"));
    const char *cname = env->GetStringUTFChars(name, nullptr);
    bool page = !strcmp(cname, "com.valvesoftware.steamlink.SteamLink");
    env->ReleaseStringUTFChars(name, cname);
    if (!page) return;
    LOG("connection page created, scheduling its Connect press");
    std::thread([] {  // its library is only loaded after this, and opens its socket soon after that
        for (int ms = 0; ms < 10000 && !dlopen("libshell_arm64-v8a.so", RTLD_NOW | RTLD_NOLOAD); ms++) usleep(1000);
        dl_iterate_phdr(hookAppImports, nullptr);
    }).detach();

    jobject window = env->CallObjectMethod(activity, env->GetMethodID(actCls, "getWindow", "()Landroid/view/Window;"));
    jclass winCls = env->FindClass("android/view/Window");
    jobject decor = env->CallObjectMethod(window, env->GetMethodID(winCls, "getDecorView", "()Landroid/view/View;"));
    if (g_acDecorView) env->DeleteGlobalRef(g_acDecorView);
    g_acDecorView = env->NewGlobalRef(decor);

    if (!g_acSelf) g_acSelf = env->NewGlobalRef(thiz);
    if (!g_acHandler) {
        jclass looperCls = env->FindClass("android/os/Looper");
        jobject looper = env->CallStaticObjectMethod(looperCls, env->GetStaticMethodID(looperCls, "getMainLooper", "()Landroid/os/Looper;"));
        jclass handlerCls = env->FindClass("android/os/Handler");
        g_acHandler = env->NewGlobalRef(env->NewObject(handlerCls, env->GetMethodID(handlerCls, "<init>", "(Landroid/os/Looper;)V"), looper));
    }
    jclass handlerCls = env->GetObjectClass(g_acHandler);
    jmethodID postDelayed = env->GetMethodID(handlerCls, "postDelayed", "(Ljava/lang/Runnable;J)Z");
    // The error page from a previous failed attempt needs the same tap first, to go Back.
    for (jlong delayMs : {4000, 9000, 14000})
        env->CallBooleanMethod(g_acHandler, postDelayed, g_acSelf, delayMs);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
}

// The point the Connect button (or the error page's Back button, at the same spot) sits at, on the
// page's own 3200x1600 display.
constexpr float kConnectX = 1779, kConnectY = 1340;

static void autoConnectRun(JNIEnv *env, jobject) {
    // Skip once a stream is already flowing, so a later scheduled tap cannot misclick inside it.
    if (nowNs() - g_lastVideoImage < 2000000000 || !g_acDecorView) return;
    // Only on the glasses, where nothing can be clicked by hand: on the phone's own screen (display 0)
    // the user picks a computer and presses Connect. A page no longer shown has no display at all.
    jobject display = env->CallObjectMethod(
        g_acDecorView, env->GetMethodID(env->GetObjectClass(g_acDecorView), "getDisplay", "()Landroid/view/Display;"));
    if (!display || !env->CallIntMethod(display, env->GetMethodID(env->GetObjectClass(display), "getDisplayId", "()I")))
        return;
    jclass meCls = env->FindClass("android/view/MotionEvent");
    jmethodID obtain = env->GetStaticMethodID(meCls, "obtain", "(JJIFFI)Landroid/view/MotionEvent;");
    jclass clockCls = env->FindClass("android/os/SystemClock");
    jmethodID uptimeMillis = env->GetStaticMethodID(clockCls, "uptimeMillis", "()J");
    jlong downTime = env->CallStaticLongMethod(clockCls, uptimeMillis);
    jclass viewCls = env->GetObjectClass(g_acDecorView);
    jmethodID dispatch = env->GetMethodID(viewCls, "dispatchTouchEvent", "(Landroid/view/MotionEvent;)Z");
    jmethodID recycle = env->GetMethodID(meCls, "recycle", "()V");
    // A real ~200ms hold, matching the proven-working `adb shell input touchscreen swipe ... 200`:
    // a zero-duration down/up only shifts the button's focus state without registering as a click.
    jobject down = env->CallStaticObjectMethod(meCls, obtain, downTime, downTime, 0 /* ACTION_DOWN */, kConnectX, kConnectY, 0);
    env->CallBooleanMethod(g_acDecorView, dispatch, down);
    env->CallVoidMethod(down, recycle);
    usleep(200000);
    jlong upTime = env->CallStaticLongMethod(clockCls, uptimeMillis);
    jobject up = env->CallStaticObjectMethod(meCls, obtain, downTime, upTime, 1 /* ACTION_UP */, kConnectX, kConnectY, 0);
    env->CallBooleanMethod(g_acDecorView, dispatch, up);
    env->CallVoidMethod(up, recycle);
    LOG("auto-tapped the connection page at %.0f,%.0f", kConnectX, kConnectY);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
}

static void registerAutoConnect(ANativeActivity *activity) {
    static bool done;
    if (done) return;
    done = true;
    JNIEnv *env = activity->env;
    env->PushLocalFrame(16);
    // FindClass only searches the bootstrap loader here, same reason loadHuaweiRuntime() above
    // uses the activity's own ClassLoader instead, to see classes3.dex's one class.
    jclass actCls = env->GetObjectClass(activity->clazz);
    jobject loader = env->CallObjectMethod(activity->clazz, env->GetMethodID(actCls, "getClassLoader", "()Ljava/lang/ClassLoader;"));
    jclass loaderCls = env->GetObjectClass(loader);
    jmethodID loadClass = env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jclass cls = (jclass)env->CallObjectMethod(loader, loadClass, env->NewStringUTF("com.hvrshim.AutoConnect"));
    if (env->ExceptionCheck() || !cls) {
        env->ExceptionClear();
        LOG("com.hvrshim.AutoConnect missing, the connection page will need a manual tap");
        env->PopLocalFrame(nullptr);
        return;
    }
    JNINativeMethod methods[] = {{"created", "(Landroid/app/Activity;)V", (void *)autoConnectCreated},
                                 {"run", "()V", (void *)autoConnectRun}};
    env->RegisterNatives(cls, methods, 2);
    jclass tap = (jclass)env->CallObjectMethod(loader, loadClass, env->NewStringUTF("com.hvrshim.TouchTap"));
    if (!env->ExceptionCheck() && tap) {
        g_tapClass = (jclass)env->NewGlobalRef(tap);
        g_tapFingers = env->GetStaticFieldID(tap, "fingers", "I");
        g_tapSwiped = env->GetStaticFieldID(tap, "swipedLeft", "Z");
        g_tapBattery = env->GetStaticMethodID(tap, "battery", "()I");
        env->CallStaticVoidMethod(tap, env->GetStaticMethodID(tap, "start", "(Landroid/content/Context;)V"), activity->clazz);
    }
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    jobject ac = env->NewObject(cls, env->GetMethodID(cls, "<init>", "()V"));
    jobject app = env->CallObjectMethod(activity->clazz, env->GetMethodID(env->GetObjectClass(activity->clazz), "getApplication",
                                                                          "()Landroid/app/Application;"));
    jclass appCls = env->FindClass("android/app/Application");
    env->CallVoidMethod(app, env->GetMethodID(appCls, "registerActivityLifecycleCallbacks",
                                               "(Landroid/app/Application$ActivityLifecycleCallbacks;)V"), ac);
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->PopLocalFrame(nullptr);
}

// Huawei's VR launcher starts this activity directly, without the PC to connect to, and Steam Link
// then quits. A connection is only valid for one SteamVR run, so open the connection page instead.
static bool hasConnection(ANativeActivity *activity) {
    JNIEnv *env = activity->env;
    env->PushLocalFrame(16);
    jobject self = activity->clazz;
    jclass act = env->GetObjectClass(self), intentCls = env->FindClass("android/content/Intent");
    jobject intent = env->CallObjectMethod(self, env->GetMethodID(act, "getIntent", "()Landroid/content/Intent;"));
    jmethodID hasExtra = env->GetMethodID(intentCls, "hasExtra", "(Ljava/lang/String;)Z");
    // The connection page always sets sOriginalPackage, even to stop a stream.
    bool ok = env->CallBooleanMethod(intent, hasExtra, env->NewStringUTF("sArgs")) ||
              env->CallBooleanMethod(intent, hasExtra, env->NewStringUTF("sOriginalPackage"));
    if (!ok) {
        LOG("started from the VR launcher, opening the connection page");
        jobject page = env->NewObject(intentCls, env->GetMethodID(intentCls, "<init>", "()V"));
        env->CallObjectMethod(page, env->GetMethodID(intentCls, "setClassName",
                                  "(Landroid/content/Context;Ljava/lang/String;)Landroid/content/Intent;"), self,
                              env->NewStringUTF("com.valvesoftware.steamlink.SteamLink"));
        env->CallObjectMethod(page, env->GetMethodID(intentCls, "addFlags", "(I)Landroid/content/Intent;"), 0x10000000);  // NEW_TASK
        env->CallVoidMethod(self, env->GetMethodID(act, "startActivity", "(Landroid/content/Intent;)V"), page);
    }
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    env->PopLocalFrame(nullptr);
    return ok;
}

// The phone's Wi-Fi dozes, delaying packets by about 20 ms. The high-performance lock turns power saving
// off. It is held until the process ends.
static void keepWifiAwake(ANativeActivity *activity) {
    JNIEnv *env = activity->env;
    static jobject lock;
    if (lock) return;
    env->PushLocalFrame(16);
    jclass ctx = env->FindClass("android/content/Context"), wifiCls = env->FindClass("android/net/wifi/WifiManager");
    jobject app = env->CallObjectMethod(activity->clazz, env->GetMethodID(ctx, "getApplicationContext", "()Landroid/content/Context;"));
    jobject wifi = env->CallObjectMethod(app, env->GetMethodID(ctx, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"),
                                         env->NewStringUTF("wifi"));
    jobject l = env->CallObjectMethod(wifi, env->GetMethodID(wifiCls, "createWifiLock",
                                          "(ILjava/lang/String;)Landroid/net/wifi/WifiManager$WifiLock;"),
                                      3 /* WIFI_MODE_FULL_HIGH_PERF */, env->NewStringUTF("hvr-shim"));
    if (l && !env->ExceptionCheck())
        env->CallVoidMethod(l, env->GetMethodID(env->GetObjectClass(l), "acquire", "()V"));
    if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); }
    else lock = env->NewGlobalRef(l);
    LOG("high performance Wi-Fi lock %s", lock ? "held" : "failed");
    env->PopLocalFrame(nullptr);
}

// Huawei's SDK writes over ten thousand lines a second from inside this process (an error for every button of a
// controller that is off, a line per input sync), which keeps the phone's log service busy on a whole core.
static void quietHuawei(const __android_log_message *m) {
    for (const char *tag : {"CtrlCpp", "HxrController", "HxrSession", "HvrFramework", "HvrFrameworkClass"})
        if (m->tag && !strcmp(m->tag, tag)) return;
    __android_log_logd_logger(m);
}

EXPORT void ANativeActivity_onCreate(ANativeActivity *activity, void *, size_t) {
    __android_log_set_logger(quietHuawei);
    registerAutoConnect(activity);  // before hasConnection() can start the connection page
    if (!hasConnection(activity)) return ANativeActivity_finish(activity);
    keepWifiAwake(activity);
    g_missed = {};
    ANativeActivityCallbacks *cb = activity->callbacks;
    cb->onStart = [](ANativeActivity *) { g_missed.started = true; };
    cb->onResume = [](ANativeActivity *) { g_missed.resumed = true; };
    cb->onPause = [](ANativeActivity *) { g_missed.resumed = false; };
    cb->onStop = [](ANativeActivity *) { g_missed.started = false; };
    cb->onWindowFocusChanged = [](ANativeActivity *, int f) { g_missed.focus = f; };
    cb->onInputQueueCreated = [](ANativeActivity *, AInputQueue *q) { g_missed.input = q; };
    cb->onInputQueueDestroyed = [](ANativeActivity *, AInputQueue *) { g_missed.input = nullptr; };
    cb->onNativeWindowCreated = startApp;
}
