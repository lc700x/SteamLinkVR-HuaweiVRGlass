// Puts the controllers' battery in SteamVR's status bar. Steam Link does not pass it on, so the phone sends it to this
// small SteamVR driver, which sets it on Steam Link's controllers, and their model too, as Steam Link's driver keeps the
// first one until SteamVR restarts. It adds no devices of its own.
#include <winsock2.h>
#include <openvr_driver.h>
#include <cstdio>
#include <cstring>

using namespace vr;

namespace {

constexpr unsigned short kPort = 47801;  // see sendBattery in shim.cpp
constexpr ULONGLONG kStale = 60000;      // the phone sends every 10 s

class Battery : public IServerTrackedDeviceProvider {
    SOCKET sock = INVALID_SOCKET;
    int level[2] = {-1, -1};  // left, right, in percent; -1 if unknown
    int kind = -1;            // 0 6DoF, 1 CF20, 2 phone, -1 if the app does not tell
    ULONGLONG heard = 0, next = 0;
    int shown[k_unMaxTrackedDeviceCount];  // the level last set on each device
    bool ours = false;                     // a controller of ours has a known level

public:
    EVRInitError Init(IVRDriverContext *context) override {
        VR_INIT_SERVER_DRIVER_CONTEXT(context);
        for (int &s : shown) s = -1;
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in any = {};
        any.sin_family = AF_INET;
        any.sin_port = htons(kPort);
        u_long nonblocking = 1;
        if (sock == INVALID_SOCKET || ioctlsocket(sock, FIONBIO, &nonblocking) ||
            bind(sock, (const sockaddr *)&any, sizeof any))
            VRDriverLog()->Log("battery: cannot listen");  // SteamVR runs on without the battery icons
        return VRInitError_None;
    }

    void Cleanup() override {
        if (sock != INVALID_SOCKET) closesocket(sock);
        sock = INVALID_SOCKET;
        WSACleanup();
        VR_CLEANUP_SERVER_DRIVER_CONTEXT();
    }

    const char *const *GetInterfaceVersions() override { return k_InterfaceVersions; }

    void RunFrame() override {
        const ULONGLONG now = GetTickCount64();
        char packet[32];
        for (int n, i = 0; i < 8 && (n = recv(sock, packet, sizeof packet - 1, 0)) > 0; i++) {
            packet[n] = 0;
            int left, right, k = -1;
            if (sscanf_s(packet, "HVRB1 %d %d %d", &left, &right, &k) < 2 || left < -1 || left > 100 || right < -1 ||
                right > 100)
                continue;
            level[0] = left;
            level[1] = right;
            kind = k >= 0 && k <= 2 ? k : -1;
            heard = now;
        }
        if (ours) hideHeadsetBattery();  // every frame, as Steam Link reports it again from time to time
        if (now < next) return;
        next = now + 1000;
        ours = false;
        const bool fresh = heard && now - heard < kStale;
        for (uint32_t i = 1; i < k_unMaxTrackedDeviceCount; i++) apply(i, fresh);
    }

    bool ShouldBlockStandbyMode() override { return false; }
    void EnterStandby() override {}
    void LeaveStandby() override {}

private:
    // Steam's dashboard bar hides both controller batteries while the headset reports one, and draws the headset's from
    // the PC's own battery, so a desktop PC shows nothing at all. Without the headset's flag the controllers appear.
    void hideHeadsetBattery() {
        auto *props = VRProperties();
        const PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(k_unTrackedDeviceIndex_Hmd);
        if (c != k_ulInvalidPropertyContainer && props->GetBoolProperty(c, Prop_DeviceProvidesBatteryStatus_Bool))
            props->SetBoolProperty(c, Prop_DeviceProvidesBatteryStatus_Bool, false);
    }

    void apply(uint32_t i, bool fresh) {
        auto *props = VRProperties();
        const PropertyContainerHandle_t c = props->TrackedDeviceToPropertyContainer(i);
        if (c == k_ulInvalidPropertyContainer) return;
        ETrackedPropertyError error;
        // Only controllers that show one of our models, so other headsets' controllers are left alone.
        const std::string model = props->GetStringProperty(c, Prop_RenderModelName_String, &error);
        if (model.rfind("{huaweivr_models}/", 0) != 0) {
            shown[i] = -1;
            return;
        }
        const int role = props->GetInt32Property(c, Prop_ControllerRoleHint_Int32, &error);
        if (role != TrackedControllerRole_LeftHand && role != TrackedControllerRole_RightHand) return;
        if (fresh && kind >= 0) {
            const char *models[] = {role == TrackedControllerRole_RightHand ? "huawei_controller_right" : "huawei_controller_left",
                                    "huawei_cf20", "huawei_phone"};
            const std::string wanted = std::string("{huaweivr_models}/rendermodels/") + models[kind];
            if (model != wanted) {
                error = props->SetStringProperty(c, Prop_RenderModelName_String, wanted.c_str());
                VRDriverLog()->Log(("model: " + wanted + " error " + std::to_string((int)error)).c_str());
            }
        }
        const int percent = fresh ? level[role == TrackedControllerRole_RightHand] : -1;
        // Set again every second while known: Steam Link's driver sets its devices up anew when the app reconnects.
        if (percent < 0 && shown[i] < 0) return;
        ETrackedPropertyError provides = props->SetBoolProperty(c, Prop_DeviceProvidesBatteryStatus_Bool, percent >= 0);
        if (percent >= 0) props->SetFloatProperty(c, Prop_DeviceBatteryPercentage_Float, percent / 100.f);
        if (percent != shown[i]) {
            char line[96];
            snprintf(line, sizeof line, "battery: device %u %d%% (error %d)", i, percent, (int)provides);
            VRDriverLog()->Log(line);
        }
        shown[i] = percent;
        ours |= percent >= 0;
    }
} battery;

}  // namespace

extern "C" __declspec(dllexport) void *HmdDriverFactory(const char *name, int *code) {
    if (!strcmp(name, IServerTrackedDeviceProvider_Version)) return &battery;
    if (code) *code = VRInitError_Init_InterfaceNotFound;
    return nullptr;
}
