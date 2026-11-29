/*
 * SurroundBT Audio — CoreAudio HAL Virtual Loopback Driver (MIT License)
 * 2-channel 48 kHz / 44.1 kHz Float32 virtual audio device ("Surround BT Audio")
 * Routes macOS system audio output directly into its input stream for Surround BT.
 */

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <math.h>
#include <os/lock.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#define kPlugIn_BundleID        "app.surroundbt.audio.driver"
#define kDevice_UID             "app.surroundbt.audio.loopback.2ch"
#define kDevice_ModelUID        "app.surroundbt.audio.model.2ch"
#define kDevice_Name            "Surround BT Audio"
#define kDevice_Manufacturer    "Surround BT"

#define kChannels               2
#define kBitsPerChannel         32
#define kBytesPerFrame          (kChannels * (kBitsPerChannel / 8))
#define kRingFrames             65536U
#define kRingMask               (kRingFrames - 1U)
#define kZeroTimeStampPeriod    512U
#define kSafetyOffsetFrames     64U

#define kMinVolumeDB            (-96.0f)
#define kMaxVolumeDB            (0.0f)

enum {
    kObjectID_PlugIn              = kAudioObjectPlugInObject, /* 1 */
    kObjectID_Device              = 2,
    kObjectID_Stream_Input        = 3,
    kObjectID_Stream_Output       = 4,
    kObjectID_Volume_Output       = 5,
    kObjectID_Mute_Output         = 6
};

/* Global driver state */
static AudioServerPlugInHostRef gHost = NULL;
static uint32_t                 gRefCount = 0;
static os_unfair_lock           gStateLock = OS_UNFAIR_LOCK_INIT;

static Float64                  gSampleRate = 48000.0;
static Float64                  gHostTicksPerFrame = 0.0;
static uint64_t                 gAnchorHostTime = 0;
static uint64_t                 gIOClients = 0;
static uint32_t                 gClockSeed = 1;

static Float32                  gVolumeScalar = 1.0f;
static Float32                  gVolumeGain = 1.0f;
static uint32_t                 gMute = 0;

/* Lock-free audio loopback ring buffer */
static float                    gRing[kRingFrames * kChannels];
static _Atomic uint64_t         gWriteEnd = 0;
static _Atomic uint64_t         gWriteValidStart = 0;

static void UpdateHostTicksPerFrame(Float64 sampleRate) {
    struct mach_timebase_info tb;
    mach_timebase_info(&tb);
    Float64 ticksPerSec = (1000000000.0 * (Float64)tb.denom) / (Float64)tb.numer;
    gHostTicksPerFrame = ticksPerSec / sampleRate;
}

static Float32 ScalarToDB(Float32 scalar) {
    if (scalar <= 0.0f) return kMinVolumeDB;
    if (scalar >= 1.0f) return kMaxVolumeDB;
    return kMinVolumeDB + scalar * (kMaxVolumeDB - kMinVolumeDB);
}

static Float32 DBToScalar(Float32 db) {
    if (db <= kMinVolumeDB) return 0.0f;
    if (db >= kMaxVolumeDB) return 1.0f;
    return (db - kMinVolumeDB) / (kMaxVolumeDB - kMinVolumeDB);
}

static Float32 ScalarToLinearGain(Float32 scalar) {
    if (scalar <= 0.0f) return 0.0f;
    if (scalar >= 1.0f) return 1.0f;
    return powf(10.0f, ScalarToDB(scalar) / 20.0f);
}

static AudioStreamBasicDescription MakeASBD(Float64 sr) {
    AudioStreamBasicDescription asbd;
    memset(&asbd, 0, sizeof(asbd));
    asbd.mSampleRate       = sr;
    asbd.mFormatID         = kAudioFormatLinearPCM;
    asbd.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    asbd.mBytesPerPacket   = kBytesPerFrame;
    asbd.mFramesPerPacket  = 1;
    asbd.mBytesPerFrame    = kBytesPerFrame;
    asbd.mChannelsPerFrame = kChannels;
    asbd.mBitsPerChannel   = kBitsPerChannel;
    return asbd;
}

/* Forward declarations of AudioServerPlugIn interface */
static HRESULT  SBT_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
static ULONG    SBT_AddRef(void* inDriver);
static ULONG    SBT_Release(void* inDriver);
static OSStatus SBT_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus SBT_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID);
static OSStatus SBT_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus SBT_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus SBT_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus SBT_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static OSStatus SBT_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static Boolean  SBT_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus SBT_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus SBT_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus SBT_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus SBT_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData);
static OSStatus SBT_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus SBT_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus SBT_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed);
static OSStatus SBT_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace);
static OSStatus SBT_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
static OSStatus SBT_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer);
static OSStatus SBT_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

static AudioServerPlugInDriverInterface gDriverInterface = {
    NULL,
    SBT_QueryInterface,
    SBT_AddRef,
    SBT_Release,
    SBT_Initialize,
    SBT_CreateDevice,
    SBT_DestroyDevice,
    SBT_AddDeviceClient,
    SBT_RemoveDeviceClient,
    SBT_PerformDeviceConfigurationChange,
    SBT_AbortDeviceConfigurationChange,
    SBT_HasProperty,
    SBT_IsPropertySettable,
    SBT_GetPropertyDataSize,
    SBT_GetPropertyData,
    SBT_SetPropertyData,
    SBT_StartIO,
    SBT_StopIO,
    SBT_GetZeroTimeStamp,
    SBT_WillDoIOOperation,
    SBT_BeginIOOperation,
    SBT_DoIOOperation,
    SBT_EndIOOperation
};

static AudioServerPlugInDriverInterface* gDriverInterfacePtr = &gDriverInterface;
static AudioServerPlugInDriverRef        gDriverRef = &gDriverInterfacePtr;

/* CFPlugIn factory entry point */
void* SurroundBTAudio_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID) {
    (void)inAllocator;
    if (CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return gDriverRef;
    }
    return NULL;
}

/* IUnknown */
static HRESULT SBT_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    (void)inDriver;
    if (!outInterface) return kAudioHardwareIllegalOperationError;
    CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    if (!req) return E_NOINTERFACE;
    Boolean match = CFEqual(req, IUnknownUUID) || CFEqual(req, kAudioServerPlugInDriverInterfaceUUID);
    CFRelease(req);
    if (match) {
        SBT_AddRef(inDriver);
        *outInterface = gDriverRef;
        return S_OK;
    }
    *outInterface = NULL;
    return E_NOINTERFACE;
}

static ULONG SBT_AddRef(void* inDriver) {
    (void)inDriver;
    os_unfair_lock_lock(&gStateLock);
    ULONG r = ++gRefCount;
    os_unfair_lock_unlock(&gStateLock);
    return r;
}

static ULONG SBT_Release(void* inDriver) {
    (void)inDriver;
    os_unfair_lock_lock(&gStateLock);
    ULONG r = gRefCount > 0 ? --gRefCount : 0;
    os_unfair_lock_unlock(&gStateLock);
    return r;
}

static OSStatus SBT_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    (void)inDriver;
    os_unfair_lock_lock(&gStateLock);
    gHost = inHost;
    UpdateHostTicksPerFrame(gSampleRate);
    memset(gRing, 0, sizeof(gRing));
    atomic_store(&gWriteEnd, 0);
    atomic_store(&gWriteValidStart, 0);
    os_unfair_lock_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus SBT_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID) {
    (void)inDriver; (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus SBT_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID) {
    (void)inDriver; (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus SBT_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientInfo;
    return kAudioHardwareNoError;
}

static OSStatus SBT_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientInfo;
    return kAudioHardwareNoError;
}

static OSStatus SBT_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inChangeInfo;
    os_unfair_lock_lock(&gStateLock);
    if (inChangeAction == 44100 || inChangeAction == 48000) {
        gSampleRate = (Float64)inChangeAction;
        UpdateHostTicksPerFrame(gSampleRate);
        gClockSeed++;
        memset(gRing, 0, sizeof(gRing));
        atomic_store(&gWriteEnd, 0);
        atomic_store(&gWriteValidStart, 0);
    }
    os_unfair_lock_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus SBT_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inChangeAction; (void)inChangeInfo;
    return kAudioHardwareNoError;
}

/* ---- Property helpers per object ---- */

static Boolean HasPlugInProperty(const AudioObjectPropertyAddress* addr) {
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            return true;
        default:
            return false;
    }
}

static Boolean HasDeviceProperty(const AudioObjectPropertyAddress* addr) {
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyStreams:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
        case kAudioDevicePropertyPreferredChannelLayout:
        case kAudioDevicePropertyZeroTimeStampPeriod:
            return true;
        default:
            return false;
    }
}

static Boolean HasStreamProperty(const AudioObjectPropertyAddress* addr) {
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
        default:
            return false;
    }
}

static Boolean HasControlProperty(AudioObjectID obj, const AudioObjectPropertyAddress* addr) {
    switch (addr->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
            return true;
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyDecibelRange:
        case kAudioLevelControlPropertyConvertScalarToDecibels:
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            return obj == kObjectID_Volume_Output;
        case kAudioBooleanControlPropertyValue:
            return obj == kObjectID_Mute_Output;
        default:
            return false;
    }
}

static Boolean SBT_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress) {
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress) return false;
    switch (inObjectID) {
        case kObjectID_PlugIn:          return HasPlugInProperty(inAddress);
        case kObjectID_Device:          return HasDeviceProperty(inAddress);
        case kObjectID_Stream_Input:
        case kObjectID_Stream_Output:   return HasStreamProperty(inAddress);
        case kObjectID_Volume_Output:
        case kObjectID_Mute_Output:     return HasControlProperty(inObjectID, inAddress);
        default:                        return false;
    }
}

static OSStatus SBT_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress || !outIsSettable) return kAudioHardwareIllegalOperationError;
    *outIsSettable = false;
    if (inObjectID == kObjectID_Device && inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        *outIsSettable = true;
    } else if ((inObjectID == kObjectID_Stream_Input || inObjectID == kObjectID_Stream_Output) &&
               (inAddress->mSelector == kAudioStreamPropertyVirtualFormat ||
                inAddress->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        *outIsSettable = true;
    } else if (inObjectID == kObjectID_Volume_Output &&
               (inAddress->mSelector == kAudioLevelControlPropertyScalarValue ||
                inAddress->mSelector == kAudioLevelControlPropertyDecibelValue)) {
        *outIsSettable = true;
    } else if (inObjectID == kObjectID_Mute_Output &&
               inAddress->mSelector == kAudioBooleanControlPropertyValue) {
        *outIsSettable = true;
    }
    return kAudioHardwareNoError;
}

static OSStatus SBT_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize) {
    (void)inDriver; (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (!inAddress || !outDataSize) return kAudioHardwareIllegalOperationError;
    *outDataSize = 0;

    if (inObjectID == kObjectID_PlugIn) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
            case kAudioObjectPropertyClass:
            case kAudioObjectPropertyOwner:
                *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyManufacturer:
            case kAudioPlugInPropertyResourceBundle:
                *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwnedObjects:
            case kAudioPlugInPropertyDeviceList:
            case kAudioPlugInPropertyTranslateUIDToDevice:
                *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    if (inObjectID == kObjectID_Device) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
            case kAudioObjectPropertyClass:
            case kAudioObjectPropertyOwner:
            case kAudioDevicePropertyTransportType:
            case kAudioDevicePropertyClockDomain:
            case kAudioDevicePropertyDeviceIsAlive:
            case kAudioDevicePropertyDeviceIsRunning:
            case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            case kAudioDevicePropertyLatency:
            case kAudioDevicePropertySafetyOffset:
            case kAudioDevicePropertyIsHidden:
            case kAudioDevicePropertyZeroTimeStampPeriod:
                *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioObjectPropertyName:
            case kAudioObjectPropertyManufacturer:
            case kAudioDevicePropertyDeviceUID:
            case kAudioDevicePropertyModelUID:
                *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioDevicePropertyRelatedDevices:
                *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwnedObjects:
                if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                    *outDataSize = sizeof(AudioObjectID);
                } else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                    *outDataSize = 3 * sizeof(AudioObjectID);
                } else {
                    *outDataSize = 4 * sizeof(AudioObjectID);
                }
                return kAudioHardwareNoError;
            case kAudioObjectPropertyControlList:
                if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                    *outDataSize = 0;
                } else {
                    *outDataSize = 2 * sizeof(AudioObjectID);
                }
                return kAudioHardwareNoError;
            case kAudioDevicePropertyStreams:
                if (inAddress->mScope == kAudioObjectPropertyScopeInput || inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                    *outDataSize = sizeof(AudioObjectID);
                } else {
                    *outDataSize = 2 * sizeof(AudioObjectID);
                }
                return kAudioHardwareNoError;
            case kAudioDevicePropertyNominalSampleRate:
                *outDataSize = sizeof(Float64); return kAudioHardwareNoError;
            case kAudioDevicePropertyAvailableNominalSampleRates:
                *outDataSize = 2 * sizeof(AudioValueRange); return kAudioHardwareNoError;
            case kAudioDevicePropertyPreferredChannelsForStereo:
                *outDataSize = 2 * sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyPreferredChannelLayout:
                *outDataSize = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription));
                return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    if (inObjectID == kObjectID_Stream_Input || inObjectID == kObjectID_Stream_Output) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
            case kAudioObjectPropertyClass:
            case kAudioObjectPropertyOwner:
            case kAudioStreamPropertyIsActive:
            case kAudioStreamPropertyDirection:
            case kAudioStreamPropertyTerminalType:
            case kAudioStreamPropertyStartingChannel:
            case kAudioStreamPropertyLatency:
                *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioObjectPropertyName:
                *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioStreamPropertyVirtualFormat:
            case kAudioStreamPropertyPhysicalFormat:
                *outDataSize = sizeof(AudioStreamBasicDescription); return kAudioHardwareNoError;
            case kAudioStreamPropertyAvailableVirtualFormats:
            case kAudioStreamPropertyAvailablePhysicalFormats:
                *outDataSize = 2 * sizeof(AudioStreamRangedDescription); return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    if (inObjectID == kObjectID_Volume_Output || inObjectID == kObjectID_Mute_Output) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
            case kAudioObjectPropertyClass:
            case kAudioObjectPropertyOwner:
            case kAudioControlPropertyScope:
            case kAudioControlPropertyElement:
            case kAudioBooleanControlPropertyValue:
                *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioLevelControlPropertyScalarValue:
            case kAudioLevelControlPropertyDecibelValue:
            case kAudioLevelControlPropertyConvertScalarToDecibels:
            case kAudioLevelControlPropertyConvertDecibelsToScalar:
                *outDataSize = sizeof(Float32); return kAudioHardwareNoError;
            case kAudioLevelControlPropertyDecibelRange:
                *outDataSize = sizeof(AudioValueRange); return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    return kAudioHardwareBadObjectError;
}

static OSStatus SBT_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    (void)inDriver; (void)inClientProcessID;
    if (!inAddress || !outDataSize || !outData) return kAudioHardwareIllegalOperationError;

    /* ---- PlugIn ---- */
    if (inObjectID == kObjectID_PlugIn) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
                if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
                *(AudioClassID*)outData = kAudioObjectClassID;
                *outDataSize = sizeof(AudioClassID);
                return kAudioHardwareNoError;
            case kAudioObjectPropertyClass:
                if (inDataSize < sizeof(AudioClassID)) return kAudioHardwareBadPropertySizeError;
                *(AudioClassID*)outData = kAudioPlugInClassID;
                *outDataSize = sizeof(AudioClassID);
                return kAudioHardwareNoError;
            case kAudioObjectPropertyOwner:
                if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                *(AudioObjectID*)outData = kAudioObjectUnknown;
                *outDataSize = sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            case kAudioObjectPropertyManufacturer:
                if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
                *(CFStringRef*)outData = CFSTR(kDevice_Manufacturer);
                *outDataSize = sizeof(CFStringRef);
                return kAudioHardwareNoError;
            case kAudioPlugInPropertyResourceBundle:
                if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError;
                *(CFStringRef*)outData = CFSTR("");
                *outDataSize = sizeof(CFStringRef);
                return kAudioHardwareNoError;
            case kAudioObjectPropertyOwnedObjects:
            case kAudioPlugInPropertyDeviceList:
                if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                *(AudioObjectID*)outData = kObjectID_Device;
                *outDataSize = sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            case kAudioPlugInPropertyTranslateUIDToDevice:
                if (inDataSize < sizeof(AudioObjectID) || inQualifierDataSize < sizeof(CFStringRef) || !inQualifierData)
                    return kAudioHardwareBadPropertySizeError;
                *(AudioObjectID*)outData = CFEqual(*(CFStringRef*)inQualifierData, CFSTR(kDevice_UID))
                    ? kObjectID_Device : kAudioObjectUnknown;
                *outDataSize = sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    /* ---- Device ---- */
    if (inObjectID == kObjectID_Device) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
                *(AudioClassID*)outData = kAudioObjectClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyClass:
                *(AudioClassID*)outData = kAudioDeviceClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwner:
                *(AudioObjectID*)outData = kObjectID_PlugIn; *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioObjectPropertyName:
                *(CFStringRef*)outData = CFSTR(kDevice_Name); *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioObjectPropertyManufacturer:
                *(CFStringRef*)outData = CFSTR(kDevice_Manufacturer); *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioDevicePropertyDeviceUID:
                *(CFStringRef*)outData = CFSTR(kDevice_UID); *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioDevicePropertyModelUID:
                *(CFStringRef*)outData = CFSTR(kDevice_ModelUID); *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioDevicePropertyTransportType:
                *(UInt32*)outData = kAudioDeviceTransportTypeVirtual; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyRelatedDevices:
                *(AudioObjectID*)outData = kObjectID_Device; *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioDevicePropertyClockDomain:
                *(UInt32*)outData = 0; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyDeviceIsAlive:
            case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
                *(UInt32*)outData = 1; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyIsHidden:
            case kAudioDevicePropertyLatency:
                *(UInt32*)outData = 0; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertySafetyOffset:
                *(UInt32*)outData = kSafetyOffsetFrames; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyZeroTimeStampPeriod:
                *(UInt32*)outData = kZeroTimeStampPeriod; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioDevicePropertyDeviceIsRunning:
                os_unfair_lock_lock(&gStateLock);
                *(UInt32*)outData = gIOClients > 0 ? 1 : 0;
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(UInt32);
                return kAudioHardwareNoError;
            case kAudioObjectPropertyOwnedObjects: {
                AudioObjectID list[4];
                UInt32 count = 0;
                if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                    list[count++] = kObjectID_Stream_Input;
                } else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                    list[count++] = kObjectID_Stream_Output;
                    list[count++] = kObjectID_Volume_Output;
                    list[count++] = kObjectID_Mute_Output;
                } else {
                    list[count++] = kObjectID_Stream_Input;
                    list[count++] = kObjectID_Stream_Output;
                    list[count++] = kObjectID_Volume_Output;
                    list[count++] = kObjectID_Mute_Output;
                }
                UInt32 maxItems = inDataSize / sizeof(AudioObjectID);
                if (count > maxItems) count = maxItems;
                memcpy(outData, list, count * sizeof(AudioObjectID));
                *outDataSize = count * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            case kAudioObjectPropertyControlList: {
                if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                    *outDataSize = 0;
                    return kAudioHardwareNoError;
                }
                AudioObjectID list[2] = { kObjectID_Volume_Output, kObjectID_Mute_Output };
                UInt32 count = inDataSize / sizeof(AudioObjectID);
                if (count > 2) count = 2;
                memcpy(outData, list, count * sizeof(AudioObjectID));
                *outDataSize = count * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            case kAudioDevicePropertyStreams: {
                AudioObjectID list[2];
                UInt32 count = 0;
                if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                    list[count++] = kObjectID_Stream_Input;
                } else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                    list[count++] = kObjectID_Stream_Output;
                } else {
                    list[count++] = kObjectID_Stream_Input;
                    list[count++] = kObjectID_Stream_Output;
                }
                UInt32 maxItems = inDataSize / sizeof(AudioObjectID);
                if (count > maxItems) count = maxItems;
                memcpy(outData, list, count * sizeof(AudioObjectID));
                *outDataSize = count * sizeof(AudioObjectID);
                return kAudioHardwareNoError;
            }
            case kAudioDevicePropertyNominalSampleRate:
                os_unfair_lock_lock(&gStateLock);
                *(Float64*)outData = gSampleRate;
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(Float64);
                return kAudioHardwareNoError;
            case kAudioDevicePropertyAvailableNominalSampleRates: {
                AudioValueRange ranges[2] = { {44100.0, 44100.0}, {48000.0, 48000.0} };
                UInt32 count = inDataSize / sizeof(AudioValueRange);
                if (count > 2) count = 2;
                memcpy(outData, ranges, count * sizeof(AudioValueRange));
                *outDataSize = count * sizeof(AudioValueRange);
                return kAudioHardwareNoError;
            }
            case kAudioDevicePropertyPreferredChannelsForStereo: {
                if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
                UInt32* ch = (UInt32*)outData;
                ch[0] = 1; ch[1] = 2;
                *outDataSize = 2 * sizeof(UInt32);
                return kAudioHardwareNoError;
            }
            case kAudioDevicePropertyPreferredChannelLayout: {
                UInt32 needed = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) + 2 * sizeof(AudioChannelDescription));
                if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
                AudioChannelLayout* layout = (AudioChannelLayout*)outData;
                memset(layout, 0, needed);
                layout->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
                layout->mNumberChannelDescriptions = 2;
                layout->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Left;
                layout->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
                *outDataSize = needed;
                return kAudioHardwareNoError;
            }
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    /* ---- Streams ---- */
    if (inObjectID == kObjectID_Stream_Input || inObjectID == kObjectID_Stream_Output) {
        bool isInput = (inObjectID == kObjectID_Stream_Input);
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
                *(AudioClassID*)outData = kAudioObjectClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyClass:
                *(AudioClassID*)outData = kAudioStreamClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwner:
                *(AudioObjectID*)outData = kObjectID_Device; *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioObjectPropertyName:
                *(CFStringRef*)outData = isInput ? CFSTR("Surround BT Entrada") : CFSTR("Surround BT Salida");
                *outDataSize = sizeof(CFStringRef); return kAudioHardwareNoError;
            case kAudioStreamPropertyIsActive:
            case kAudioStreamPropertyStartingChannel:
                *(UInt32*)outData = 1; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioStreamPropertyDirection:
                *(UInt32*)outData = isInput ? 1 : 0; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioStreamPropertyTerminalType:
                *(UInt32*)outData = isInput ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeSpeaker;
                *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioStreamPropertyLatency:
                *(UInt32*)outData = 0; *outDataSize = sizeof(UInt32); return kAudioHardwareNoError;
            case kAudioStreamPropertyVirtualFormat:
            case kAudioStreamPropertyPhysicalFormat:
                os_unfair_lock_lock(&gStateLock);
                *(AudioStreamBasicDescription*)outData = MakeASBD(gSampleRate);
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(AudioStreamBasicDescription);
                return kAudioHardwareNoError;
            case kAudioStreamPropertyAvailableVirtualFormats:
            case kAudioStreamPropertyAvailablePhysicalFormats: {
                AudioStreamRangedDescription fmts[2];
                fmts[0].mFormat = MakeASBD(44100.0);
                fmts[0].mSampleRateRange = (AudioValueRange){44100.0, 44100.0};
                fmts[1].mFormat = MakeASBD(48000.0);
                fmts[1].mSampleRateRange = (AudioValueRange){48000.0, 48000.0};
                UInt32 count = inDataSize / sizeof(AudioStreamRangedDescription);
                if (count > 2) count = 2;
                memcpy(outData, fmts, count * sizeof(AudioStreamRangedDescription));
                *outDataSize = count * sizeof(AudioStreamRangedDescription);
                return kAudioHardwareNoError;
            }
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    /* ---- Volume & Mute Controls ---- */
    if (inObjectID == kObjectID_Volume_Output) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
                *(AudioClassID*)outData = kAudioLevelControlClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyClass:
                *(AudioClassID*)outData = kAudioVolumeControlClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwner:
                *(AudioObjectID*)outData = kObjectID_Device; *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioControlPropertyScope:
                *(AudioObjectPropertyScope*)outData = kAudioObjectPropertyScopeOutput; *outDataSize = sizeof(AudioObjectPropertyScope); return kAudioHardwareNoError;
            case kAudioControlPropertyElement:
                *(AudioObjectPropertyElement*)outData = kAudioObjectPropertyElementMain; *outDataSize = sizeof(AudioObjectPropertyElement); return kAudioHardwareNoError;
            case kAudioLevelControlPropertyScalarValue:
                os_unfair_lock_lock(&gStateLock);
                *(Float32*)outData = gVolumeScalar;
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(Float32);
                return kAudioHardwareNoError;
            case kAudioLevelControlPropertyDecibelValue:
                os_unfair_lock_lock(&gStateLock);
                *(Float32*)outData = ScalarToDB(gVolumeScalar);
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(Float32);
                return kAudioHardwareNoError;
            case kAudioLevelControlPropertyDecibelRange:
                *(AudioValueRange*)outData = (AudioValueRange){kMinVolumeDB, kMaxVolumeDB};
                *outDataSize = sizeof(AudioValueRange);
                return kAudioHardwareNoError;
            case kAudioLevelControlPropertyConvertScalarToDecibels:
                *(Float32*)outData = ScalarToDB(*(Float32*)outData);
                *outDataSize = sizeof(Float32);
                return kAudioHardwareNoError;
            case kAudioLevelControlPropertyConvertDecibelsToScalar:
                *(Float32*)outData = DBToScalar(*(Float32*)outData);
                *outDataSize = sizeof(Float32);
                return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    if (inObjectID == kObjectID_Mute_Output) {
        switch (inAddress->mSelector) {
            case kAudioObjectPropertyBaseClass:
                *(AudioClassID*)outData = kAudioBooleanControlClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyClass:
                *(AudioClassID*)outData = kAudioMuteControlClassID; *outDataSize = sizeof(AudioClassID); return kAudioHardwareNoError;
            case kAudioObjectPropertyOwner:
                *(AudioObjectID*)outData = kObjectID_Device; *outDataSize = sizeof(AudioObjectID); return kAudioHardwareNoError;
            case kAudioControlPropertyScope:
                *(AudioObjectPropertyScope*)outData = kAudioObjectPropertyScopeOutput; *outDataSize = sizeof(AudioObjectPropertyScope); return kAudioHardwareNoError;
            case kAudioControlPropertyElement:
                *(AudioObjectPropertyElement*)outData = kAudioObjectPropertyElementMain; *outDataSize = sizeof(AudioObjectPropertyElement); return kAudioHardwareNoError;
            case kAudioBooleanControlPropertyValue:
                os_unfair_lock_lock(&gStateLock);
                *(UInt32*)outData = gMute;
                os_unfair_lock_unlock(&gStateLock);
                *outDataSize = sizeof(UInt32);
                return kAudioHardwareNoError;
            default:
                return kAudioHardwareUnknownPropertyError;
        }
    }

    return kAudioHardwareBadObjectError;
}

static OSStatus SBT_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData) {
    (void)inDriver; (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    if (!inAddress || !inData) return kAudioHardwareIllegalOperationError;

    if (inObjectID == kObjectID_Device && inAddress->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        Float64 sr = *(const Float64*)inData;
        if (sr != 44100.0 && sr != 48000.0) return kAudioDeviceUnsupportedFormatError;
        if (gHost && gHost->RequestDeviceConfigurationChange) {
            gHost->RequestDeviceConfigurationChange(gHost, kObjectID_Device, (UInt64)sr, NULL);
        }
        return kAudioHardwareNoError;
    }

    if ((inObjectID == kObjectID_Stream_Input || inObjectID == kObjectID_Stream_Output) &&
        (inAddress->mSelector == kAudioStreamPropertyVirtualFormat || inAddress->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
        const AudioStreamBasicDescription* asbd = (const AudioStreamBasicDescription*)inData;
        if (asbd->mFormatID != kAudioFormatLinearPCM || asbd->mChannelsPerFrame != kChannels ||
            (asbd->mSampleRate != 44100.0 && asbd->mSampleRate != 48000.0)) {
            return kAudioDeviceUnsupportedFormatError;
        }
        if (asbd->mSampleRate != gSampleRate && gHost && gHost->RequestDeviceConfigurationChange) {
            gHost->RequestDeviceConfigurationChange(gHost, kObjectID_Device, (UInt64)asbd->mSampleRate, NULL);
        }
        return kAudioHardwareNoError;
    }

    if (inObjectID == kObjectID_Volume_Output) {
        if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
        Float32 val = *(const Float32*)inData;
        Float32 scalar = (inAddress->mSelector == kAudioLevelControlPropertyDecibelValue) ? DBToScalar(val) : val;
        if (scalar < 0.0f) scalar = 0.0f;
        if (scalar > 1.0f) scalar = 1.0f;
        os_unfair_lock_lock(&gStateLock);
        gVolumeScalar = scalar;
        gVolumeGain = ScalarToLinearGain(scalar);
        os_unfair_lock_unlock(&gStateLock);
        if (gHost && gHost->PropertiesChanged) {
            AudioObjectPropertyAddress changed[2] = {
                { kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
                { kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
            };
            gHost->PropertiesChanged(gHost, kObjectID_Volume_Output, 2, changed);
        }
        return kAudioHardwareNoError;
    }

    if (inObjectID == kObjectID_Mute_Output && inAddress->mSelector == kAudioBooleanControlPropertyValue) {
        if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        UInt32 m = (*(const UInt32*)inData) ? 1 : 0;
        os_unfair_lock_lock(&gStateLock);
        gMute = m;
        os_unfair_lock_unlock(&gStateLock);
        if (gHost && gHost->PropertiesChanged) {
            AudioObjectPropertyAddress changed = {
                kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
            };
            gHost->PropertiesChanged(gHost, kObjectID_Mute_Output, 1, &changed);
        }
        return kAudioHardwareNoError;
    }

    return kAudioHardwareUnsupportedOperationError;
}

/* ---- Real-time IO & Clock ---- */

static OSStatus SBT_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    os_unfair_lock_lock(&gStateLock);
    if (gIOClients == 0) {
        gAnchorHostTime = mach_absolute_time();
        memset(gRing, 0, sizeof(gRing));
        atomic_store_explicit(&gWriteEnd, 0, memory_order_release);
        atomic_store_explicit(&gWriteValidStart, 0, memory_order_release);
    }
    gIOClients++;
    os_unfair_lock_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus SBT_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    os_unfair_lock_lock(&gStateLock);
    if (gIOClients > 0) gIOClients--;
    if (gIOClients == 0) {
        memset(gRing, 0, sizeof(gRing));
        atomic_store_explicit(&gWriteEnd, 0, memory_order_release);
        atomic_store_explicit(&gWriteValidStart, 0, memory_order_release);
    }
    os_unfair_lock_unlock(&gStateLock);
    return kAudioHardwareNoError;
}

static OSStatus SBT_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    uint64_t now = mach_absolute_time();
    Float64 ticksPerPeriod = gHostTicksPerFrame * (Float64)kZeroTimeStampPeriod;
    uint64_t elapsed = now > gAnchorHostTime ? (now - gAnchorHostTime) : 0;
    uint64_t periods = (uint64_t)((Float64)elapsed / ticksPerPeriod);
    *outSampleTime = (Float64)(periods * (uint64_t)kZeroTimeStampPeriod);
    *outHostTime   = gAnchorHostTime + (uint64_t)((Float64)periods * ticksPerPeriod);
    *outSeed       = gClockSeed;
    return kAudioHardwareNoError;
}

static OSStatus SBT_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;
    bool willDo = (inOperationID == kAudioServerPlugInIOOperationWriteMix ||
                   inOperationID == kAudioServerPlugInIOOperationReadInput);
    if (outWillDo) *outWillDo = willDo;
    if (outWillDoInPlace) *outWillDoInPlace = true;
    return kAudioHardwareNoError;
}

static OSStatus SBT_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return kAudioHardwareNoError;
}

static OSStatus SBT_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer) {
    (void)inDriver; (void)inDeviceObjectID; (void)inStreamObjectID; (void)inClientID; (void)ioSecondaryBuffer;
    if (!ioMainBuffer || !inIOCycleInfo) return kAudioHardwareNoError;

    float* buf = (float*)ioMainBuffer;

    if (inOperationID == kAudioServerPlugInIOOperationWriteMix) {
        if (inIOCycleInfo->mOutputTime.mSampleTime < 0) return kAudioHardwareNoError;
        uint64_t start = (uint64_t)inIOCycleInfo->mOutputTime.mSampleTime;
        uint64_t prevEnd = atomic_load_explicit(&gWriteEnd, memory_order_relaxed);
        Float32 gain = gMute ? 0.0f : gVolumeGain;

        /* Zero any silence gap between previous write and current write */
        if (prevEnd > 0 && start > prevEnd) {
            uint64_t gap = start - prevEnd;
            if (gap > kRingFrames) gap = kRingFrames;
            uint64_t z0 = start - gap;
            for (uint64_t f = z0; f < start; f++) {
                uint32_t idx = (uint32_t)(f & kRingMask) * kChannels;
                gRing[idx]     = 0.0f;
                gRing[idx + 1] = 0.0f;
            }
        }

        for (UInt32 i = 0; i < inIOBufferFrameSize; i++) {
            uint32_t idx = (uint32_t)((start + i) & kRingMask) * kChannels;
            gRing[idx]     = buf[i * kChannels]     * gain;
            gRing[idx + 1] = buf[i * kChannels + 1] * gain;
        }

        uint64_t newEnd = start + inIOBufferFrameSize;
        uint64_t validStart = newEnd > kRingFrames ? (newEnd - kRingFrames) : 0;
        atomic_store_explicit(&gWriteValidStart, validStart, memory_order_relaxed);
        atomic_store_explicit(&gWriteEnd, newEnd, memory_order_release);
    } else if (inOperationID == kAudioServerPlugInIOOperationReadInput) {
        if (inIOCycleInfo->mInputTime.mSampleTime < 0) {
            memset(buf, 0, (size_t)inIOBufferFrameSize * kBytesPerFrame);
            return kAudioHardwareNoError;
        }
        uint64_t start = (uint64_t)inIOCycleInfo->mInputTime.mSampleTime;
        uint64_t writeEnd = atomic_load_explicit(&gWriteEnd, memory_order_acquire);
        uint64_t validStart = atomic_load_explicit(&gWriteValidStart, memory_order_relaxed);

        if (writeEnd == 0 || start >= writeEnd || (start + inIOBufferFrameSize) <= validStart) {
            memset(buf, 0, (size_t)inIOBufferFrameSize * kBytesPerFrame);
            return kAudioHardwareNoError;
        }

        for (UInt32 i = 0; i < inIOBufferFrameSize; i++) {
            uint64_t f = start + i;
            if (f >= validStart && f < writeEnd) {
                uint32_t idx = (uint32_t)(f & kRingMask) * kChannels;
                buf[i * kChannels]     = gRing[idx];
                buf[i * kChannels + 1] = gRing[idx + 1];
            } else {
                buf[i * kChannels]     = 0.0f;
                buf[i * kChannels + 1] = 0.0f;
            }
        }
    }

    return kAudioHardwareNoError;
}

static OSStatus SBT_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return kAudioHardwareNoError;
}
