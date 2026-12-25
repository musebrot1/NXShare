#include <switch.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <string>
#include <algorithm>
#include <atomic>

#include "server.hpp"
#include "gallery.hpp"
#include "auth.hpp"
#include "ui.hpp"

#define PORT 8080

struct AppletHookContext {
    Server* server;
    std::atomic<bool>* refreshNetwork;
    std::atomic<bool>* refreshGallery;
};

static std::string getCurrentIpAddress() {
    NifmInternetConnectionStatus status{};
    NifmInternetConnectionType type{};
    u32 strength = 0;
    if (R_FAILED(nifmGetInternetConnectionStatus(&type, &strength, &status)) ||
        status != NifmInternetConnectionStatus_Connected)
        return "";

    u32 ip = 0;
    if (R_FAILED(nifmGetCurrentIpAddress(&ip)) || ip == 0)
        return "";

    char ipStr[32] = {};
    snprintf(ipStr, sizeof(ipStr), "%d.%d.%d.%d",
        (ip>>0)&0xFF, (ip>>8)&0xFF, (ip>>16)&0xFF, (ip>>24)&0xFF);
    return ipStr;
}

static bool promptKeyboard(const char* header, const char* guide, u32 minLen, std::string& out) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return false;

    swkbdConfigMakePresetPassword(&kbd);
    swkbdConfigSetHeaderText(&kbd, header);
    swkbdConfigSetGuideText(&kbd, guide);
    swkbdConfigSetStringLenMin(&kbd, minLen);
    swkbdConfigSetStringLenMax(&kbd, 32);
    swkbdConfigSetReturnButtonFlag(&kbd, 1);

    char buf[33] = {};
    Result rc = swkbdShow(&kbd, buf, sizeof(buf));
    swkbdClose(&kbd);
    if (R_FAILED(rc)) return false;
    out = buf;
    return true;
}

static void configurePin(Auth& auth, UI& ui, const std::string& ipAddress, int mediaCount) {
    if (auth.pinEnabled()) {
        std::string current;
        if (!promptKeyboard("Current PIN", "Enter the current delete PIN", 1, current)) {
            ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
            return;
        }
        if (!auth.checkPin(current)) {
            ui.drawNotice("Wrong PIN", "The delete PIN was not changed");
            svcSleepThread(1500000000ULL);
            ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
            return;
        }
    }

    std::string next;
    const char* guide = auth.pinEnabled()
        ? "New PIN, or leave blank to turn delete off"
        : "At least 4 characters";
    u32 minLen = auth.pinEnabled() ? 0 : 4;
    if (!promptKeyboard(auth.pinEnabled() ? "Change PIN" : "Set delete PIN", guide, minLen, next)) {
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }

    if (next.empty()) {
        auth.clear();
        ui.drawNotice("PIN removed", "Browser delete is off");
        svcSleepThread(1500000000ULL);
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }

    if (next.size() < 4) {
        ui.drawNotice("PIN too short", "Use at least 4 characters");
        svcSleepThread(1500000000ULL);
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }

    std::string confirm;
    if (!promptKeyboard("Confirm PIN", "Enter the same PIN again", 4, confirm)) {
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }
    if (confirm != next) {
        ui.drawNotice("PIN mismatch", "The two entries did not match");
        svcSleepThread(1500000000ULL);
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }

    if (!auth.save(next)) {
        ui.drawNotice("Could not save PIN", "Check the SD card and try again");
        svcSleepThread(1500000000ULL);
        ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        return;
    }

    ui.drawNotice("PIN saved", "Browser delete is on");
    svcSleepThread(1500000000ULL);
    ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
}

static void handleAppletHook(AppletHookType hook, void* param) {
    if (hook != AppletHookType_OnResume) return;

    AppletHookContext* context = static_cast<AppletHookContext*>(param);
    context->server->requestRestart();
    context->refreshNetwork->store(true);
    context->refreshGallery->store(true);
}

int main(int argc, char* argv[]) {
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    romfsInit();

    SocketInitConfig sockConf = *socketGetDefaultInitConfig();
    sockConf.sb_efficiency = 8;
    socketInitialize(&sockConf);
    nifmInitialize(NifmServiceType_User);

    printf("NXShare - Starting up...\n");

    std::string ipAddress = getCurrentIpAddress();

    Auth auth;
    auth.load();

    // Scan gallery and start server
    Gallery gallery;
    gallery.scan();
    int mediaCount = gallery.getCount();
    int galleryGeneration = gallery.getGeneration();

    Server server(PORT, &gallery, &auth);
    server.start();

    UI ui;
    ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());

    std::atomic<bool> refreshNetwork(false);
    std::atomic<bool> refreshGallery(false);
    AppletHookContext hookContext{&server, &refreshNetwork, &refreshGallery};
    AppletHookCookie hookCookie{};
    appletSetRestartMessageEnabled(true);
    appletHook(&hookCookie, handleAppletHook, &hookContext);

    int networkCheckFrames = 0;
    int albumPollFrames = 0;
    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);

        if (kDown & HidNpadButton_Plus) break;

        auto rescanGallery = [&]() {
            ui.drawScanning();
            gallery.scan();
            mediaCount = gallery.getCount();
            galleryGeneration = gallery.getGeneration();
            ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        };

        if (kDown & HidNpadButton_Y) {
            rescanGallery();
        }

        if (kDown & HidNpadButton_X) {
            configurePin(auth, ui, ipAddress, mediaCount);
        }

        if (refreshGallery.exchange(false)) {
            rescanGallery();
        }

        if (++albumPollFrames >= 180) {
            albumPollFrames = 0;
            if (gallery.albumChanged())
                rescanGallery();
        }

        if (refreshNetwork.exchange(false) || ++networkCheckFrames >= 60) {
            networkCheckFrames = 0;
            std::string newIpAddress = getCurrentIpAddress();
            if (newIpAddress != ipAddress) {
                ipAddress = newIpAddress;
                server.requestRestart();
                ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
            }
        }

        int currentGeneration = gallery.getGeneration();
        if (currentGeneration != galleryGeneration) {
            galleryGeneration = currentGeneration;
            mediaCount = gallery.getCount();
            ui.drawInfo(ipAddress, PORT, mediaCount, auth.pinEnabled());
        }

        svcSleepThread(16666666ULL);
    }

    appletUnhook(&hookCookie);
    appletSetRestartMessageEnabled(false);
    server.stop();
    nifmExit(); socketExit(); romfsExit();
    return 0;
}
