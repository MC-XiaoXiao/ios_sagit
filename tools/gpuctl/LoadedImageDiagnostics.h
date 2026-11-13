// SPDX-License-Identifier: BSD-2-Clause
#pragma once

// Query the native loaded-kext database, not files on the mounted root.
// The two-array OSKextCopyLoadedKextInfo ABI is exported by target IOKit.
static int loadedImageInfo() {
    if(geteuid())return 1;
    using Query=CFDictionaryRef (*)(CFArrayRef,CFArrayRef);
    auto query=reinterpret_cast<Query>(dlsym(RTLD_DEFAULT,"OSKextCopyLoadedKextInfo"));
    if(!query){puts("GPU_LOADED_IMAGES status=unavailable reason=missing_native_query");return 1;}
    const void *ids[]={CFSTR("org.darwin.driver.QcomGPU"),CFSTR("org.darwin.driver.QcomDisplay")};
    const void *keys[]={CFSTR("CFBundleVersion"),CFSTR("OSBundleUUID"),CFSTR("OSBundleStarted")};
    CFArrayRef identifiers=CFArrayCreate(kCFAllocatorDefault,ids,2,&kCFTypeArrayCallBacks);
    CFArrayRef infoKeys=CFArrayCreate(kCFAllocatorDefault,keys,3,&kCFTypeArrayCallBacks);
    if(!identifiers || !infoKeys){if(identifiers)CFRelease(identifiers);if(infoKeys)CFRelease(infoKeys);return 1;}
    CFDictionaryRef result=query(identifiers,infoKeys);CFRelease(infoKeys);
    const auto count=[](CFDictionaryRef value)->long {
        return value && CFGetTypeID(value)==CFDictionaryGetTypeID()?long(CFDictionaryGetCount(value)):-1;
    };
    CFRelease(identifiers);
    printf("GPU_LOADED_IMAGE_QUERY loaded_count=%ld\n",count(result));
    if(!result || CFGetTypeID(result)!=CFDictionaryGetTypeID() || CFDictionaryGetCount(result)!=2) {
        if(result)CFRelease(result);puts("GPU_LOADED_IMAGES status=unavailable reason=incomplete_native_result");return 1;
    }
    struct Image {char version[64]{},uuid[33]{};} images[2];bool valid=true;
    for(unsigned i=0;i<2;++i) {
        auto entry=static_cast<CFDictionaryRef>(CFDictionaryGetValue(result,ids[i]));
        if(!entry || CFGetTypeID(entry)!=CFDictionaryGetTypeID()){valid=false;break;}
        auto version=static_cast<CFStringRef>(CFDictionaryGetValue(entry,keys[0]));
        auto uuid=static_cast<CFDataRef>(CFDictionaryGetValue(entry,keys[1]));
        auto started=static_cast<CFBooleanRef>(CFDictionaryGetValue(entry,keys[2]));
        if(!version || CFGetTypeID(version)!=CFStringGetTypeID() ||
            !CFStringGetCString(version,images[i].version,sizeof(images[i].version),kCFStringEncodingASCII) ||
            !images[i].version[0] || strspn(images[i].version,"0123456789.")!=strlen(images[i].version) ||
            !uuid || CFGetTypeID(uuid)!=CFDataGetTypeID() || CFDataGetLength(uuid)!=16 ||
            !started || CFGetTypeID(started)!=CFBooleanGetTypeID() || !CFBooleanGetValue(started)){valid=false;break;}
        const auto *bytes=CFDataGetBytePtr(uuid);bool nonzero=false;
        for(unsigned n=0;n<16;++n){nonzero|=bytes[n]!=0;snprintf(images[i].uuid+n*2,3,"%02x",bytes[n]);}
        if(!nonzero){valid=false;break;}
    }
    CFRelease(result);
    if(!valid){puts("GPU_LOADED_IMAGES status=unavailable reason=invalid_native_identity");return 1;}
    for(unsigned i=0;i<2;++i)printf("GPU_LOADED_IMAGE id=%s version=%s uuid=%s started=1 source=native_loaded_kexts\n",
        i?"org.darwin.driver.QcomDisplay":"org.darwin.driver.QcomGPU",images[i].version,images[i].uuid);
    puts("GPU_LOADED_IMAGES status=pass count=2");return 0;
}
