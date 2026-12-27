/* Who takes the firmware's screen: AnathemaFirmwareScreen.cpp itself on a made-up IOKit. It may take it only where the
 * platform driver says that this PC sleeps by idling, and only while Apple's class has the size of the published header.
 * Everywhere else probe() gives nothing, and Apple's own driver takes the screen. Run: tests/probe_test.sh */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <map>
#include <string>
typedef int IOReturn; typedef int32_t SInt32; typedef uint32_t IOSelect; typedef int IODisplayModeID, IOIndex;
enum { kIOReturnSuccess = 0, kIOPMPreventSystemSleep = 0x10, kIOPowerStateAttribute = 1, kIOFBSystemAperture = 0 };
struct IOPMPowerState { unsigned long capabilityFlags; };
struct IOPixelInformation { uint32_t activeHeight, bytesPerRow; };
struct OSObject {};
static OSObject yes, no, *kOSBooleanTrue = &yes, *kOSBooleanFalse = &no;
static std::string said;
#define IOLog(...) (said += "log")
#define OSDeclareDefaultStructors(T)
#define OSDefineMetaClassAndStructors(T, S)
struct IOService : OSObject {
    std::map<std::string, OSObject *> has;
    OSObject *getProperty(const char *k) { auto i = has.find(k); return i == has.end() ? nullptr : i->second; }
    static IOService *platform; static IOService *getPlatform() { return platform; }
    virtual IOService *probe(IOService *, SInt32 *) { return this; }
    virtual ~IOService() {}
};
IOService *IOService::platform;
struct Meta { unsigned size; unsigned getClassSize() const { return size; } };
struct IOMemoryMap { uint64_t getLength() { return 0; } };
struct IONDRVFramebuffer : IOService {
    static const Meta *const metaClass;
    void *fFrameBuffer = nullptr; IOMemoryMap *fVramMap = nullptr;
    virtual IOReturn registerPowerDriver(IOService *, IOPMPowerState *, unsigned long) { return 0; }
    virtual IOReturn setAttribute(IOSelect, uintptr_t) { return 0; }
    IOReturn getCurrentDisplayMode(IODisplayModeID *, IOIndex *) { return 1; }
    IOReturn getPixelInformation(IODisplayModeID, IOIndex, int, IOPixelInformation *) { return 1; }
};
static Meta apple = { sizeof(IONDRVFramebuffer) };
const Meta *const IONDRVFramebuffer::metaClass = &apple;
#include "driver.inc"

int main() {
    int bad = 0;
    auto check = [&](const char *what, bool takes) {
        AnathemaFirmwareScreen s; SInt32 score = 0;
        bool took = s.probe(nullptr, &score) == &s;
        if (took != takes) { printf("FAILED: %s: %s the screen\n", what, took ? "takes" : "leaves"); bad++; }
    };
    IOService platform;
    check("no platform", false);
    IOService::platform = &platform;
    check("nothing said", false);
    platform.has["AnathemaIdleSleep"] = kOSBooleanFalse; check("sleeps with S3", false);
    platform.has["AnathemaIdleSleep"] = kOSBooleanTrue; check("sleeps by idling", true);
    if (!said.empty()) { puts("FAILED: speaks where nothing is wrong"); bad++; }
    apple.size += 8; check("Apple's class has grown", false); apple.size -= 8;
    if (said.empty()) { puts("FAILED: silent about Apple's class"); bad++; }
    platform.has.clear(); check("the word taken back", false);
    puts(bad ? "probe: FAILED" : "probe: ok");
    return bad != 0;
}
