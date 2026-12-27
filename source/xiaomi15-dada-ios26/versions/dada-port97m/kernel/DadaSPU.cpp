/*
 * Minimal AppleSPUHIDDevice provider for Xiaomi 15 (dada) virtual motion &
 * orientation services, ported from hackios-redmi-k90-annibale AnnibaleSPU.cpp.
 *
 * Requires IORegistryEntry::setRegistryEntryID(uint64_t) (patched into
 * iokit/IOKit/IORegistryEntry.h and iokit/Kernel/IORegistryEntry.cpp by dada_imu.py).
 */
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOPlatformExpert.h>
#include <sys/errno.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

#ifndef DADA_SPU_PLUGIN_PATH
#define DADA_SPU_PLUGIN_PATH "/redwood/lib/AppleSPULib.plugin"
#endif

extern "C" void redwood_tl(const char *format, ...) __printflike(1, 2);
extern "C" uint64_t gDadaSPUVirtualID;

uint64_t gDadaSPUVirtualID;
static class AppleSPUHIDDevice *gDadaSPU;
static IOLock *gDadaSPUProxyLock;
static IOService *gDadaSPUProxies[16];
static IOService *gDadaSPUProxyParents[16];
static uint32_t gDadaSPUProxyCount;
static uint32_t gDadaSPUOpenCount;
static const UInt32 kDadaSPUFastPathType = 2;
static const UInt32 kDadaSPUFastPathLegacyType = 'HIDF';

static inline bool
isFastPathClientType(UInt32 type)
{
	return type == kDadaSPUFastPathType || type == kDadaSPUFastPathLegacyType;
}

class DadaSPUHIDNode;

static void
setNumberProperty(IOService *service, const char *key, uint64_t value)
{
	OSNumber *number = OSNumber::withNumber(value, 32);
	if (number != nullptr) {
		service->setProperty(key, number);
		number->release();
	}
}

class AppleSPUHIDDeviceUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(AppleSPUHIDDeviceUserClient);

	IOBufferMemoryDescriptor *fQueue;
	UInt32 fClientType;
	uint64_t fLastEventSeq;

public:
	bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOService *getService(void) APPLE_KEXT_OVERRIDE;
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) APPLE_KEXT_OVERRIDE;
	IOReturn fastPathCall(uint32_t selector, IOExternalMethodArguments *arguments);
};

OSDefineMetaClassAndStructors(AppleSPUHIDDeviceUserClient, IOUserClient);

class IOHIDEventService : public IOService
{
	OSDeclareDefaultStructors(IOHIDEventService);
};

OSDefineMetaClassAndStructors(IOHIDEventService, IOService);

class IOHIDDevice : public IOHIDEventService
{
	OSDeclareDefaultStructors(IOHIDDevice);
};

OSDefineMetaClassAndStructors(IOHIDDevice, IOHIDEventService);

bool
AppleSPUHIDDeviceUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
	if (type != 'ashd' && !isFastPathClientType(type)) {
		return false;
	}
	if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
		return false;
	}
	fClientType = type;
	fLastEventSeq = 0;
	if (isFastPathClientType(type)) {
		setNumberProperty(this, "UsagePercent", 100);
		setNumberProperty(this, "QueueSize", 0x4000);
	}
	fQueue = IOBufferMemoryDescriptor::withOptions(
	    kIOMemoryKernelUserShared | kIODirectionInOut, 0x4000);
	if (fQueue != nullptr) {
		memset(fQueue->getBytesNoCopy(), 0, 0x4000);
		if (type == 'ashd') {
			uint8_t *bytes = (uint8_t *)fQueue->getBytesNoCopy();
			/* SPUDataQueue header expected by AppleSPULib attach path. */
			*(uint32_t *)(bytes + 0x00) = 0x4000 - 0xC0;
			*(uint32_t *)(bytes + 0x04) = 0x00070006;
		}
	}
	return fQueue != nullptr;
}

void
AppleSPUHIDDeviceUserClient::free(void)
{
	if (fQueue != nullptr) {
		fQueue->release();
		fQueue = nullptr;
	}
	IOUserClient::free();
}

IOReturn
AppleSPUHIDDeviceUserClient::clientClose(void)
{
	terminate();
	return kIOReturnSuccess;
}

IOService *
AppleSPUHIDDeviceUserClient::getService(void)
{
	if (isFastPathClientType(fClientType)) {
		return this;
	}
	return IOUserClient::getService();
}

IOReturn
AppleSPUHIDDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory)
{
	if (type != 0 || fQueue == nullptr || memory == nullptr) {
		return kIOReturnUnsupported;
	}
	fQueue->retain();
	*memory = fQueue;
	if (options != nullptr) {
		*options = 0;
	}
	return kIOReturnSuccess;
}

IOReturn
AppleSPUHIDDeviceUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference)
{
	(void)dispatch;
	(void)target;
	(void)reference;
	if (arguments == nullptr) {
		return kIOReturnUnsupported;
	}
	if (isFastPathClientType(fClientType)) {
		return fastPathCall(selector, arguments);
	}
	if (selector > 6) {
		return kIOReturnUnsupported;
	}
	arguments->scalarOutputCount = 0;
	if ((selector == 0 || selector == 6) && arguments->structureOutput != nullptr) {
		uint32_t output_size = arguments->structureOutputSize;
		memset(arguments->structureOutput, 0, output_size);
		arguments->structureOutputSize = output_size;
	} else {
		arguments->structureOutputSize = 0;
	}
	arguments->structureOutputDescriptorSize = 0;
	return kIOReturnSuccess;
}

class DadaSPUHIDNode : public IOHIDDevice
{
	OSDeclareDefaultStructors(DadaSPUHIDNode);

	IOLock *fEventLock;
	uint8_t fEvent[256];
	uint32_t fEventLength;
	uint64_t fEventSeq;

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void free(void) APPLE_KEXT_OVERRIDE;
	IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
	    OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
	void storeEvent(const void *data, uint32_t length);
	uint32_t takeEvent(void *destination, uint32_t capacity, uint64_t *lastSeq);
};

OSDefineMetaClassAndStructors(DadaSPUHIDNode, IOHIDDevice);

IOReturn
AppleSPUHIDDeviceUserClient::fastPathCall(uint32_t selector, IOExternalMethodArguments *arguments)
{
	static uint32_t fp_logs;
	if (fp_logs < 12u) {
		fp_logs++;
		redwood_tl("DadaSPU: fastPathCall sel=%u type=0x%x\n", (unsigned)selector, (unsigned)fClientType);
	}
	uint32_t scalar_output_capacity = arguments->scalarOutputCount;
	IOByteCount structure_output_size = arguments->structureOutputSize;
	arguments->scalarOutputCount = 0;
	arguments->structureOutputSize = 0;
	switch (selector) {
	case 0:
		if (arguments->structureOutput != nullptr) {
			memset(arguments->structureOutput, 0, structure_output_size);
			arguments->structureOutputSize = structure_output_size;
		}
		return kIOReturnSuccess;
	case 1:
		if (arguments->scalarOutput != nullptr && scalar_output_capacity > 0) {
			arguments->scalarOutput[0] = 0;
			arguments->scalarOutputCount = 1;
		}
		return kIOReturnSuccess;
	case 2: {
		DadaSPUHIDNode *node = (DadaSPUHIDNode *)getProvider();
		uint8_t *bytes = fQueue != nullptr ? (uint8_t *)fQueue->getBytesNoCopy() : nullptr;
		if (node == nullptr || bytes == nullptr) {
			return kIOReturnNotReady;
		}
		uint32_t copied = node->takeEvent(bytes + 4, 0x4000 - 4, &fLastEventSeq);
		*(uint32_t *)bytes = copied;
		return kIOReturnSuccess;
	}
	default:
		return kIOReturnUnsupported;
	}
}

class AppleSPUHIDDevice : public DadaSPUHIDNode
{
	OSDeclareDefaultStructors(AppleSPUHIDDevice);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleSPUHIDDevice, DadaSPUHIDNode);

class AppleSPUHIDDriver : public DadaSPUHIDNode
{
	OSDeclareDefaultStructors(AppleSPUHIDDriver);
};

OSDefineMetaClassAndStructors(AppleSPUHIDDriver, DadaSPUHIDNode);

class AppleSPUHIDService : public DadaSPUHIDNode
{
	OSDeclareDefaultStructors(AppleSPUHIDService);
};

OSDefineMetaClassAndStructors(AppleSPUHIDService, DadaSPUHIDNode);

class AppleSPUTimesync : public IOService
{
	OSDeclareDefaultStructors(AppleSPUTimesync);

	static OSDictionary *copyTimesync(void);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	OSPtr<OSObject> copyProperty(const OSSymbol *aKey) const APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleSPUTimesync, IOService);

class AppleSPU : public IOService
{
	OSDeclareDefaultStructors(AppleSPU);

public:
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleSPU, IOService);

OSDictionary *
AppleSPUTimesync::copyTimesync(void)
{
	uint64_t ap, continuous;
	clock_sec_t seconds;
	clock_nsec_t nanoseconds;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ap);
	absolutetime_to_nanoseconds(mach_continuous_time(), &continuous);
	clock_get_calendar_nanotime(&seconds, &nanoseconds);

	const struct {
		const char *key;
		uint64_t value;
	} clocks[] = {
		{ "ap", ap },
		{ "ap-cont", continuous },
		{ "spu", ap },
		{ "calendar", (uint64_t)seconds * NSEC_PER_SEC + nanoseconds },
	};
	const unsigned int count = sizeof(clocks) / sizeof(clocks[0]);
	OSDictionary *timesync = OSDictionary::withCapacity(count);
	for (unsigned int i = 0; timesync != nullptr && i < count; i++) {
		OSNumber *number = OSNumber::withNumber(clocks[i].value, 64);
		if (number == nullptr || !timesync->setObject(clocks[i].key, number)) {
			OSSafeReleaseNULL(timesync);
		}
		OSSafeReleaseNULL(number);
	}
	return timesync;
}

OSPtr<OSObject>
AppleSPUTimesync::copyProperty(const OSSymbol *aKey) const
{
	return aKey->isEqualTo("timesync") ? copyTimesync() : IOService::copyProperty(aKey);
}

bool
AppleSPUTimesync::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	OSDictionary *timesync = copyTimesync();
	if (timesync == nullptr) {
		return false;
	}
	setProperty("timesync", timesync);
	timesync->release();
	registerService(kIOServiceSynchronous);
	return true;
}

bool
AppleSPU::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}
	setNumberProperty(this, "slaveAlignment", 0x40);
	registerService(kIOServiceSynchronous);
	return true;
}

static void
setSPUProviderProperties(IOService *service)
{
	service->setProperty("Built-In", kOSBooleanTrue);
	service->setProperty("Transport", "SPU");
	service->setProperty("HIDServiceSupport", kOSBooleanTrue);
	setNumberProperty(service, "UsagePercent", 100);
	setNumberProperty(service, "QueueSize", 0x4000);
	setNumberProperty(service, "PrimaryUsagePage", 0x20);
	setNumberProperty(service, "PrimaryUsage", 0x8a);
	service->setProperty("IOUserClientClass", "AppleSPUHIDDeviceUserClient");

#ifndef DADA_IOHID_PLUGIN_PATH
#define DADA_IOHID_PLUGIN_PATH "/redwood/lib/IOHIDLib.plugin"
#endif

	OSDictionary *plugins = OSDictionary::withCapacity(3);
	OSString *path = OSString::withCString(DADA_SPU_PLUGIN_PATH);
	OSString *hidpath = OSString::withCString(DADA_IOHID_PLUGIN_PATH);
	if (plugins != nullptr && path != nullptr && hidpath != nullptr) {
		plugins->setObject("3BC5CC87-845E-48AB-A9C2-9436001BA68A", path);
		plugins->setObject("7ACF5332-1A35-4893-87CB-BA64E1887FAE", path);
		plugins->setObject("0B842ADD-C395-4352-95F6-6585EB515623", hidpath);
		service->setProperty("IOCFPlugInTypes", plugins);
	}
	if (path != nullptr) path->release();
	if (hidpath != nullptr) hidpath->release();
	if (plugins != nullptr) plugins->release();
}

bool
DadaSPUHIDNode::start(IOService *provider)
{
	if (fEventLock == nullptr) {
		fEventLock = IOLockAlloc();
	}
	if (fEventLock == nullptr) {
		return false;
	}
	setSPUProviderProperties(this);
	return IOService::start(provider);
}

void
DadaSPUHIDNode::free(void)
{
	if (fEventLock != nullptr) {
		IOLockFree(fEventLock);
		fEventLock = nullptr;
	}
	IOService::free();
}

void
DadaSPUHIDNode::storeEvent(const void *data, uint32_t length)
{
	if (fEventLock == nullptr || data == nullptr || length == 0) {
		return;
	}
	if (length > sizeof(fEvent)) {
		length = sizeof(fEvent);
	}
	IOLockLock(fEventLock);
	memcpy(fEvent, data, length);
	fEventLength = length;
	fEventSeq++;
	IOLockUnlock(fEventLock);
}

uint32_t
DadaSPUHIDNode::takeEvent(void *destination, uint32_t capacity, uint64_t *lastSeq)
{
	uint32_t length = 0;
	if (fEventLock == nullptr || destination == nullptr || lastSeq == nullptr) {
		return 0;
	}
	IOLockLock(fEventLock);
	if (fEventLength > 0 && fEventSeq != *lastSeq) {
		length = fEventLength;
		if (length > capacity) {
			length = capacity;
		}
		memcpy(destination, fEvent, length);
		*lastSeq = fEventSeq;
	}
	IOLockUnlock(fEventLock);
	return length;
}

bool
AppleSPUHIDDevice::start(IOService *provider)
{
	setName("AppleSPUHIDDevice");
	if (!DadaSPUHIDNode::start(provider)) {
		return false;
	}
	registerService(kIOServiceSynchronous);
	setSPUProviderProperties(this);
	return true;
}

IOReturn
DadaSPUHIDNode::newUserClient(task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler)
{
	if (handler == nullptr || (type != 'ashd' && !isFastPathClientType(type))) {
		redwood_tl("DadaSPU: newUserClient REJECT type=0x%x regID=%llu\n",
		    (unsigned)type, (unsigned long long)getRegistryEntryID());
		return kIOReturnUnsupported;
	}
	uint32_t open_count = __atomic_add_fetch(&gDadaSPUOpenCount, 1u, __ATOMIC_RELAXED);
	if (open_count <= 20u) {
		redwood_tl("DadaSPU: newUserClient OK #%u type=0x%x regID=%llu\n",
		    open_count, (unsigned)type, (unsigned long long)getRegistryEntryID());
	}
	AppleSPUHIDDevice *spu = __atomic_load_n(&gDadaSPU, __ATOMIC_ACQUIRE);
	if (spu != nullptr) {
		setNumberProperty(spu, "DadaOpenCount", open_count);
	}
	AppleSPUHIDDeviceUserClient *client = OSTypeAlloc(AppleSPUHIDDeviceUserClient);
	if (client == nullptr || !client->initWithTask(owningTask, securityID, type, properties) ||
	    !client->attach(this) || !client->start(this)) {
		OSSafeReleaseNULL(client);
		return kIOReturnError;
	}
	*handler = client;
	return kIOReturnSuccess;
}

static bool
findProxyLocked(uint64_t value)
{
	for (uint32_t i = 0; i < gDadaSPUProxyCount; i++) {
		if (gDadaSPUProxies[i] != nullptr &&
		    gDadaSPUProxies[i]->getRegistryEntryID() == value) {
			return true;
		}
	}
	return false;
}

static bool
createVirtualServiceChain(uint64_t value)
{
	AppleSPUHIDDevice *spu = __atomic_load_n(&gDadaSPU, __ATOMIC_ACQUIRE);
	IOLock *lock = __atomic_load_n(&gDadaSPUProxyLock, __ATOMIC_ACQUIRE);
	if (value == 0 || spu == nullptr || lock == nullptr) {
		return false;
	}
	IOLockLock(lock);
	bool found = findProxyLocked(value);
	bool full = gDadaSPUProxyCount >= sizeof(gDadaSPUProxies) / sizeof(gDadaSPUProxies[0]);
	IOLockUnlock(lock);
	if (found) {
		return true;
	}
	if (full) {
		return false;
	}

	AppleSPUHIDService *service = OSTypeAlloc(AppleSPUHIDService);
	AppleSPUHIDDriver *driver = OSTypeAlloc(AppleSPUHIDDriver);
	if (driver == nullptr || service == nullptr) {
		OSSafeReleaseNULL(driver);
		OSSafeReleaseNULL(service);
		return false;
	}
	if (!driver->init() || !service->init()) {
		OSSafeReleaseNULL(service);
		OSSafeReleaseNULL(driver);
		return false;
	}
	service->setName("AppleSPUHIDService");
	service->setProperty("Built-In", kOSBooleanTrue);
	service->setProperty("Transport", "SPU");
	driver->setName("AppleSPUHIDDriver");
	driver->setProperty("Built-In", kOSBooleanTrue);
	driver->setProperty("Transport", "SPU");
	setNumberProperty(driver, "PrimaryUsagePage", 0x20);
	setNumberProperty(driver, "PrimaryUsage", 0x8a);
	bool attached = service->attach(spu) &&
	    service->start(spu) &&
	    driver->attach(service) && driver->start(service);
	if (!attached) {
		if (driver->getProvider() != nullptr) {
			driver->detach(service);
		}
		if (service->getProvider() != nullptr) {
			service->detach(spu);
		}
		OSSafeReleaseNULL(service);
		OSSafeReleaseNULL(driver);
		return false;
	}
	driver->setRegistryEntryID(value);

	IOLockLock(lock);
	found = findProxyLocked(value);
	full = gDadaSPUProxyCount >= sizeof(gDadaSPUProxies) / sizeof(gDadaSPUProxies[0]);
	if (!found && !full) {
		gDadaSPUProxies[gDadaSPUProxyCount] = driver;
		gDadaSPUProxyParents[gDadaSPUProxyCount] = service;
		gDadaSPUProxyCount++;
	}
	IOLockUnlock(lock);

	if (found || full) {
		driver->detach(service);
		service->detach(spu);
		OSSafeReleaseNULL(driver);
		OSSafeReleaseNULL(service);
		return found;
	}
	driver->registerService(kIOServiceAsynchronous);
	return true;
}

extern "C" bool
DadaSPUStart(void)
{
	if (__atomic_load_n(&gDadaSPU, __ATOMIC_ACQUIRE) != nullptr) {
		return true;
	}
	IOLock *lock = IOLockAlloc();
	if (lock == nullptr) {
		return false;
	}
	IOPlatformExpert *platform = IOService::getPlatform();
	if (platform == nullptr) {
		IOLockFree(lock);
		return false;
	}
	AppleSPUHIDDevice *service = OSTypeAlloc(AppleSPUHIDDevice);
	if (service == nullptr || !service->init() || !service->attach(platform) ||
	    !service->start(platform)) {
		OSSafeReleaseNULL(service);
		IOLockFree(lock);
		return false;
	}
	__atomic_store_n(&gDadaSPUProxyLock, lock, __ATOMIC_RELEASE);
	__atomic_store_n(&gDadaSPU, service, __ATOMIC_RELEASE);
	AppleSPUTimesync *timesync = OSTypeAlloc(AppleSPUTimesync);
	if (timesync != nullptr && (!timesync->init() || !timesync->attach(platform) ||
	    !timesync->start(platform))) {
		OSSafeReleaseNULL(timesync);
	} else if (timesync != nullptr) {
		timesync->release();
	}
	AppleSPU *spu = OSTypeAlloc(AppleSPU);
	if (spu != nullptr && (!spu->init() || !spu->attach(platform) || !spu->start(platform))) {
		OSSafeReleaseNULL(spu);
	} else if (spu != nullptr) {
		spu->release();
	}
	IOLog("DadaSPU: AppleSPUHIDDevice, AppleSPUTimesync, AppleSPU registered (plugin=%s)\n",
	    DADA_SPU_PLUGIN_PATH);
	return true;
}

extern "C" int
dada_spu_set_virtual_id(uint64_t value)
{
	__atomic_store_n(&gDadaSPUVirtualID, value, __ATOMIC_RELEASE);
	if (__atomic_load_n(&gDadaSPU, __ATOMIC_ACQUIRE) == nullptr) {
		return ENXIO;
	}
	return createVirtualServiceChain(value) ? 0 : ENOMEM;
}

extern "C" int
dada_spu_post_event(uint64_t registry_id, const void *data, uint32_t length)
{
	if (registry_id == 0 || data == nullptr || length == 0) {
		return EINVAL;
	}
	IOLock *lock = __atomic_load_n(&gDadaSPUProxyLock, __ATOMIC_ACQUIRE);
	if (lock == nullptr) {
		return ENOENT;
	}
	DadaSPUHIDNode *target = nullptr;
	IOLockLock(lock);
	for (uint32_t i = 0; i < gDadaSPUProxyCount; i++) {
		IOService *node = gDadaSPUProxies[i];
		if (node != nullptr && node->getRegistryEntryID() == registry_id) {
			target = (DadaSPUHIDNode *)node;
			target->retain();
			break;
		}
	}
	IOLockUnlock(lock);
	if (target == nullptr) {
		return ENOENT;
	}
	target->storeEvent(data, length);
	target->release();
	return 0;
}
