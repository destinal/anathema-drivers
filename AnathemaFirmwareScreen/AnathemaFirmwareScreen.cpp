// The firmware's picture, on a PC that sleeps without S3.
//
// Where no driver of ours knows the graphics chip, Apple's IONDRVFramebuffer shows the picture the firmware left. It says
// kIOPMPreventSystemSleep in all its power states (initForPM, IONDRVFramebuffer.cpp, published), because after an S3 nobody
// could set the screen up again. In idle sleep nothing loses its power, so the reason is gone. The picture would stay, too,
// for everybody to see: it is painted black. Apple's class has kept a copy by then and puts it back (saveFramebuffer(), IOFramebuffer.cpp).
// This is the same driver, by its published class; only the flag is left out, and only where the platform driver says
// that this PC sleeps by idling (AnathemaIdleSleep). Everywhere else probe() steps back and Apple's own takes the screen.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/ndrvsupport/IONDRVFramebuffer.h>
#include "states.h"

class AnathemaFirmwareScreen : public IONDRVFramebuffer {
    OSDeclareDefaultStructors(AnathemaFirmwareScreen)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    IOReturn registerPowerDriver(IOService *driver, IOPMPowerState *states, unsigned long count) override;
    IOReturn setAttribute(IOSelect attribute, uintptr_t value) override;
};
OSDefineMetaClassAndStructors(AnathemaFirmwareScreen, IONDRVFramebuffer)

IOService *AnathemaFirmwareScreen::probe(IOService *provider, SInt32 *score) {
    IOService *platform = getPlatform();
    if (!platform || platform->getProperty("AnathemaIdleSleep") != kOSBooleanTrue) return nullptr;
    // our members would lie on top of Apple's if its class had grown since the header was published
    if (IONDRVFramebuffer::metaClass->getClassSize() != sizeof(IONDRVFramebuffer)) {
        IOLog("AnathemaFirmwareScreen: Apple's class is %u bytes, not %u: left alone, this PC won't sleep\n",
              IONDRVFramebuffer::metaClass->getClassSize(), (unsigned)sizeof(IONDRVFramebuffer));
        return nullptr;
    }
    return IONDRVFramebuffer::probe(provider, score);
}

IOReturn AnathemaFirmwareScreen::registerPowerDriver(IOService *driver, IOPMPowerState *states, unsigned long count) {
    IOPMPowerState own[kMostStates];
    if (driver != this || !statesThatSleep(own, states, count)) return IONDRVFramebuffer::registerPowerDriver(driver, states, count);
    IOLog("AnathemaFirmwareScreen: the firmware's screen lets this PC sleep\n");
    return IONDRVFramebuffer::registerPowerDriver(driver, own, count);      // the kernel keeps a copy
}

IOReturn AnathemaFirmwareScreen::setAttribute(IOSelect attribute, uintptr_t value) {
    IODisplayModeID mode;
    IOIndex depth;
    IOPixelInformation info;
    if (attribute == kIOPowerStateAttribute && !value && fFrameBuffer && fVramMap && getCurrentDisplayMode(&mode, &depth) == kIOReturnSuccess
        && getPixelInformation(mode, depth, kIOFBSystemAperture, &info) == kIOReturnSuccess) {
        uint64_t bytes = (uint64_t)info.activeHeight * info.bytesPerRow;
        if (bytes <= fVramMap->getLength()) bzero((void *)fFrameBuffer, bytes);
    }
    return IONDRVFramebuffer::setAttribute(attribute, value);
}
