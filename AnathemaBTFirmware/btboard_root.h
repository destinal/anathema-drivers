/* SPDX-License-Identifier: MIT */
/* btboard_root.h: the name of btboard.h on the device tree's root, for the kext that shows the service a Bluetooth adapter. Included once
 * by each such kext. macOS knows a class by its name, so two kexts must not have the same: the second one defines the two names before.
 * Needs LOG(), anxOff(), and gBoardLock allocated by the kext. */
#pragma once
#include "btboard.h"
#include <sys/proc.h>
#include <sys/vm.h>              /* current_proc */

/* on the adapter: the service will be told a board's name for it. The launcher of the service (r273/btstub) looks here */
static const char kBoard[] = "AnathemaBTBoard";

/* ---- the board's name, for the service only (btboard.h) ---- */

extern "C" int csproc_get_platform_binary(proc_t p);    /* XNU bsd/sys/codesign.h; com.apple.kpi.private */
extern "C" const char *cs_identity_get(proc_t p);

static bool serviceAsks()
{
	proc_t p = current_proc();
	return btboard_tell(csproc_get_platform_binary(p) != 0, cs_identity_get(p));
}

class AnathemaBTBoard : public OSDictionary {
	OSDeclareDefaultStructors(AnathemaBTBoard)
public:
	static AnathemaBTBoard *make();
	void free() override;
	using OSDictionary::getObject;
	OSObject *getObject(const OSSymbol *key) const override;

private:
	const OSSymbol *key;
	OSData *name;                   /* goes with this object: who asks us holds us until he has a hold of the answer */
};
OSDefineMetaClassAndStructors(AnathemaBTBoard, OSDictionary)

AnathemaBTBoard *AnathemaBTBoard::make()
{
	auto *b = new AnathemaBTBoard;
	if (b && b->initWithCapacity(1)) {
		b->key = OSSymbol::withCStringNoCopy(BTBOARD_KEY);
		b->name = OSData::withBytes(BTBOARD_NAME, sizeof BTBOARD_NAME);
		if (b->key && b->name)
			return b;
	}
	OSSafeReleaseNULL(b);
	return nullptr;
}

void AnathemaBTBoard::free()
{
	OSSafeReleaseNULL(key);
	OSSafeReleaseNULL(name);
	OSDictionary::free();
}

OSObject *AnathemaBTBoard::getObject(const OSSymbol *k) const
{
	if (!k || k != key)
		return OSDictionary::getObject(k);
	return serviceAsks() ? name : nullptr;
}

/* in the place of the root's own name (btboard.h): its bytes, for the service the other name. A list, a single question and the
 * kernel's own readers all take the bytes from here; a kernel thread has no signed name and gets the root's own */
class AnathemaBTBoardOver : public OSData {
	OSDeclareDefaultStructors(AnathemaBTBoardOver)
public:
	static AnathemaBTBoardOver *make(const OSData *own);
	using OSData::getBytesNoCopy;
	const void *getBytesNoCopy() const override;
};
OSDefineMetaClassAndStructors(AnathemaBTBoardOver, OSData)

static const char kBoardName[] = BTBOARD_NAME;

AnathemaBTBoardOver *AnathemaBTBoardOver::make(const OSData *own)
{
	auto *b = new AnathemaBTBoardOver;
	if (b && !b->initWithData(own))
		OSSafeReleaseNULL(b);
	return b;
}

const void *AnathemaBTBoardOver::getBytesNoCopy() const
{
	return serviceAsks() ? kBoardName : OSData::getBytesNoCopy();
}

/* gBoardLock is taken before gPastLock, never inside it */
static IOLock *gBoardLock;
static OSObject *gBoard;                /* ours on the root */
static OSData *gOwnName;                /* the root's own name, when ours is in its place */

/* the name is there by the other one of our two Bluetooth drivers: with an adapter of each kind in the PC both are at work */
static bool oursToo(const OSObject *o) { return o && !strncmp(o->getMetaClass()->getClassName(), "AnathemaBT", 10); }

/* before the service may look at `d`. true: the name is there */
static bool boardOn(IOUSBHostDevice *d)
{
	if (!gBoardLock || anxOff("btboard"))
		return false;
	IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
	if (!root)
		return false;
	IOLockLock(gBoardLock);
	bool is = false;
	if (!gBoard) {
		OSObject *name = root->copyProperty(BTBOARD_KEY), *in = root->copyProperty(BTBOARD_IN);
		is = oursToo(name) || oursToo(in);      /* it stays as long as an adapter of either carries the mark */
		OSData *own = OSDynamicCast(OSData, name);
		enum btboard_way way = btboard_way(name, own ? own->getLength() : 0, in);
		if (is)
			;
		else if (way == BTBOARD_LEAVE)
			LOG("the PC has %s already, left as it is", name ? "a board name" : "a " BTBOARD_IN);
		else {
			gBoard = way == BTBOARD_OVER ? (OSObject *)AnathemaBTBoardOver::make(own) : AnathemaBTBoard::make();
			if (gBoard && !root->setProperty(way == BTBOARD_OVER ? BTBOARD_KEY : BTBOARD_IN, gBoard))
				OSSafeReleaseNULL(gBoard);
			if (gBoard && way == BTBOARD_OVER) {
				own->retain();
				gOwnName = own;
			}
			if (gBoard)
				LOG("the Bluetooth service, and nobody else, is told the board name " BTBOARD_NAME "%s", gOwnName ? ", all others the PC's own" : "");
		}
		OSSafeReleaseNULL(name);
		OSSafeReleaseNULL(in);
	}
	is = is || gBoard;
	if (is)
		d->setProperty(kBoard, kOSBooleanTrue);
	IOLockUnlock(gBoardLock);
	root->release();
	return is;
}

/* true: the name is still there. It goes with the last adapter, or `now` */
static bool boardStays(bool now)
{
	if (!gBoardLock)
		return false;
	IOLockLock(gBoardLock);
	bool any = false;
	OSDictionary *m = gBoard ? IOService::serviceMatching("IOUSBHostDevice") : nullptr;
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	while (OSObject *o = it ? it->getNextObject() : nullptr) {
		auto *d = OSDynamicCast(IOUSBHostDevice, o);
		if (!d || d->isInactive() || d->getProperty(kBoard) != kOSBooleanTrue)
			continue;
		any = true;
		if (now)
			d->removeProperty(kBoard);
	}
	OSSafeReleaseNULL(it);
	OSSafeReleaseNULL(m);
	if (gBoard && (now || !any)) {
		IORegistryEntry *root = IORegistryEntry::fromPath("/", gIODTPlane);
		bool gone = root != nullptr;
		if (root && gOwnName) {
			OSObject *is = root->copyProperty(BTBOARD_KEY);
			gone = is != gBoard || root->setProperty(BTBOARD_KEY, gOwnName);
			OSSafeReleaseNULL(is);
		} else if (root)
			root->removeProperty(BTBOARD_IN);
		if (gone) {
			OSSafeReleaseNULL(gOwnName);
			OSSafeReleaseNULL(gBoard);
			LOG("no adapter: the board name is gone");
		}
		OSSafeReleaseNULL(root);
	}
	bool stays = gBoard != nullptr;
	IOLockUnlock(gBoardLock);
	return stays;
}
