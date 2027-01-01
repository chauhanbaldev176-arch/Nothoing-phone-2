// SPDX-License-Identifier: BSD-2-Clause
// From edi194/hakios-alioth27, drivers/iokit/hakios.alioth_baseband.cpp (after its guacamole port); pong: user clients for CommCenter alone.
// Included by coachz_baseband.cpp. libBasebandManager asserts fCPMSAgent, and CPMSAgent is nil unless the service "ApplePPM" says
// CPMSSupported. This stand-in grants no power budget, so every program but CommCenter still reads 0.
static OSNumber *ppm_zero;

static bool
ppm_caller_gets_cpms(void)
{
	char n[32] = "";
	proc_selfname(n, (int)sizeof(n));
	return strcmp(n, "CommCenter") == 0;
}

static bool
ppm_echo_admission(IOExternalMethodArguments *args)
{
	if (args->structureInput == nullptr || args->structureInputSize < 7 ||
	    args->structureOutput == nullptr || args->structureOutputSize < 7)
		return false;
	uint32_t n = args->structureInputSize < args->structureOutputSize ? args->structureInputSize :
	    args->structureOutputSize;
	bcopy(args->structureInput, args->structureOutput, n);
	uint32_t level;
	bcopy((const uint8_t *)args->structureInput + 3, &level, sizeof(level));
	if (level == 0) {
		level = 100;
		bcopy(&level, (uint8_t *)args->structureOutput + 3, sizeof(level));
	}
	return true;
}

class ApplePPMUserClient : public IOUserClient {
  OSDeclareDefaultStructors(ApplePPMUserClient)
public:
  IOReturn clientClose() override
  {
    terminate();
    return kIOReturnSuccess;
  }
  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                          OSObject *, void *) override
  {
    if (args == nullptr) return kIOReturnBadArgument;
    bool admission = selector == 0xc && ppm_echo_admission(args);
    static uint32_t logged;
    if (__atomic_fetch_add(&logged, 1u, __ATOMIC_RELAXED) < 24)
      printf("COACHZ ApplePPM user client method %u: scalar in/out %u/%u, struct in/out %u/%u%s\n",
             selector, args->scalarInputCount, args->scalarOutputCount, args->structureInputSize,
             args->structureOutputSize, admission ? " (0xc admitted)" : "");
    if (args->scalarOutput != nullptr && args->scalarOutputCount != 0)
      memset(args->scalarOutput, 0, (size_t)args->scalarOutputCount * sizeof(uint64_t));
    if (!admission && args->structureOutput != nullptr && args->structureOutputSize != 0)
      memset(args->structureOutput, 0, args->structureOutputSize);
    return kIOReturnSuccess;
  }
};
OSDefineMetaClassAndStructors(ApplePPMUserClient, IOUserClient)

class ApplePPM : public IOService {
  OSDeclareDefaultStructors(ApplePPM)
public:
  OSObject *getProperty(const OSSymbol *aKey) const APPLE_KEXT_OVERRIDE;
  OSPtr<OSDictionary> dictionaryWithProperties(void) const APPLE_KEXT_OVERRIDE;
  bool serializeProperties(OSSerialize *s) const APPLE_KEXT_OVERRIDE;
  virtual bool start(IOService *provider) APPLE_KEXT_OVERRIDE
  {
    if (!IOService::start(provider)) return false;
    setName("ApplePPM");
    if (ppm_zero == nullptr) ppm_zero = OSNumber::withNumber(0ULL, 32);
    setProperty("CPMSSupported", 1ULL, 32);
    setProperty("CPMSThermalOnlyDevice", 0ULL, 32);
    setProperty("IOUserClientClass", "ApplePPMUserClient");
    return true;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, OSDictionary *properties, IOUserClient **out) override
  {
    if (out == nullptr) return kIOReturnBadArgument;
    *out = nullptr;
    if (!ppm_caller_gets_cpms()) return kIOReturnUnsupported;   /* pong: as before for everybody else */
    ApplePPMUserClient *client = OSTypeAlloc(ApplePPMUserClient);
    if (client == nullptr) return kIOReturnNoMemory;
    if (!client->initWithTask(task, security, type, properties) || !client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *out = client;
    return kIOReturnSuccess;
  }
  IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **out) override
  {
    return newUserClient(task, security, type, nullptr, out);
  }
};
OSDefineMetaClassAndStructors(ApplePPM, IOService)

OSObject *
ApplePPM::getProperty(const OSSymbol *aKey) const
{
	if (ppm_zero && aKey && aKey->isEqualTo("CPMSSupported") && !ppm_caller_gets_cpms()) {
		return ppm_zero;
	}
	return IOService::getProperty(aKey);
}

OSPtr<OSDictionary>
ApplePPM::dictionaryWithProperties(void) const
{
	OSPtr<OSDictionary> d = IOService::dictionaryWithProperties();
	if (d && ppm_zero && !ppm_caller_gets_cpms()) {
		d->setObject("CPMSSupported", ppm_zero);
	}
	return d;
}

bool
ApplePPM::serializeProperties(OSSerialize *s) const
{
	if (!ppm_zero || ppm_caller_gets_cpms()) {
		return IOService::serializeProperties(s);
	}
	OSPtr<OSDictionary> d = dictionaryWithProperties();
	bool ok = d && d->serialize(s);
	OSSafeReleaseNULL(d);
	return ok;
}
