// SPDX-License-Identifier: BSD-2-Clause
// A matched workload for normal and priority-ring RAM boots. It changes only
// the original Family queue priorities, never the driver's scheduling policy.
#include <algorithm>
#include <vector>
#include <mach/mach_time.h>

@protocol QcomPriorityQueueDiagnostics
- (BOOL)setGPUPriority:(NSUInteger)priority;
- (NSUInteger)getGPUPriority;
- (void)setSubmissionQueue:(dispatch_queue_t)queue;
- (BOOL)qcomObserveCompletion;
- (BOOL)qcomUseGlobalTokenWaits;
- (NSDictionary *)qcomCompletionObservation;
@end

namespace PriorityContention {
static uint32_t expected(uint32_t value,unsigned steps) {
    uint32_t multiplier=1664525u,increment=1013904223u;
    while(steps) {
        if(steps&1)value=value*multiplier+increment;
        increment*=multiplier+1;multiplier*=multiplier;steps>>=1;
    }
    return value;
}
static int run(id<MTLDevice> device,bool checkpoints=false,bool deadline=false,bool replay=false,bool duplicate=false,bool foregroundSubmissionQoS=false,bool completionObservation=false,bool globalTokenWaits=false) {
    constexpr unsigned maxBackgrounds=16;
    const unsigned steps=deadline || replay?8192:1024;
    const unsigned backgrounds=checkpoints || deadline || replay?1:16,rounds=checkpoints || deadline || replay?8:24,warmup=checkpoints || deadline || replay?2:4;
    const unsigned dispatches=checkpoints?256:1,words=checkpoints?512:65536;
    NSError *error=nil;
    NSString *source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void priority_work(device uint *output [[buffer(0)]],constant uint2 &p [[buffer(1)]],uint i [[thread_position_in_grid]]) {
    uint value=i^p.y;
    for(uint j=0;j<p.x;++j)value=value*1664525u+1013904223u;
    output[i]=value;
}
)MSL";
    // The original matched workloads remain byte exact. This separate shader
    // detects skipped/replayed invocations even when their output is idempotent.
    if(replay)source=@R"MSL(
#include <metal_stdlib>
using namespace metal;
kernel void priority_work(device uint *output [[buffer(0)]],constant uint2 &p [[buffer(1)]],
    device atomic_uint *visits [[buffer(2)]],uint i [[thread_position_in_grid]]) {
    atomic_fetch_add_explicit(&visits[i*2],1u,memory_order_relaxed);
    uint value=i^p.y;
    for(uint j=0;j<p.x;++j)value=value*1664525u+1013904223u;
    output[i]=value;
    atomic_fetch_add_explicit(&visits[i*2+1],1u,memory_order_relaxed);
}
)MSL";
    const auto compileBegin=mach_absolute_time();
    auto library=[device newLibraryWithSource:source options:nil error:&error];
    auto function=library?[library newFunctionWithName:@"priority_work"]:nil;
    auto pipeline=function?[device newComputePipelineStateWithFunction:function error:&error]:nil;
    const auto compileEnd=mach_absolute_time();
    if(!pipeline){fprintf(stderr,"Priority workload compilation: %s\n",error.localizedDescription.UTF8String);return 1;}
    auto background=[device newCommandQueueWithMaxCommandBufferCount:backgrounds];
    auto foreground=[device newCommandQueue];
    if(![background respondsToSelector:@selector(setGPUPriority:)] || ![foreground respondsToSelector:@selector(setGPUPriority:)])return 1;
    auto bg=(id<QcomPriorityQueueDiagnostics>)background,fg=(id<QcomPriorityQueueDiagnostics>)foreground;
    if(![bg setGPUPriority:2] || ![fg setGPUPriority:0] || [bg getGPUPriority]!=2 || [fg getGPUPriority]!=0)return 1;
    if(globalTokenWaits && (![background respondsToSelector:@selector(qcomUseGlobalTokenWaits)] ||
       ![foreground respondsToSelector:@selector(qcomUseGlobalTokenWaits)] || ![bg qcomUseGlobalTokenWaits] || ![fg qcomUseGlobalTokenWaits]))return 1;
    if(completionObservation && (![foreground respondsToSelector:@selector(qcomObserveCompletion)] || ![fg qcomObserveCompletion]))return 1;
    if(foregroundSubmissionQoS) {
        if(![foreground respondsToSelector:@selector(setSubmissionQueue:)])return 1;
        auto attributes=dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL,QOS_CLASS_USER_INITIATED,0);
        auto target=dispatch_queue_create("metalctl.priority.foreground",attributes);
        if(!target)return 1;
        [fg setSubmissionQueue:target];
    }
    mach_timebase_info_data_t clock{};if(mach_timebase_info(&clock) || !clock.denom)return 1;
    auto ns=[&](uint64_t ticks){return double(ticks)*clock.numer/clock.denom;};
    const unsigned guard=getpagesize();
    id<MTLBuffer> outputs[maxBackgrounds+1];
    id<MTLBuffer> visits[maxBackgrounds+1]{};
    for(unsigned n=0;n<=backgrounds;++n) {
        const auto count=n==backgrounds?256u:words*dispatches;
        outputs[n]=[device newBufferWithLength:count*4+guard*2 options:MTLResourceStorageModeShared];
        if(!outputs[n].contents)return 1;
        if(replay) {
            visits[n]=[device newBufferWithLength:count*8+guard*2 options:MTLResourceStorageModeShared];
            if(!visits[n].contents)return 1;
        }
    }
    id<MTLBuffer> parametersBuffer=nil;
    if(checkpoints) {
        parametersBuffer=[device newBufferWithLength:dispatches*8+guard*2 options:MTLResourceStorageModeShared];
        if(!parametersBuffer.contents)return 1;
    }
    std::vector<double> latency;unsigned bracketed=0,longFrames=0;uint64_t checkedWords=0,checkedGuards=0,checkedInvocations=0;
    printf("GPU_CONTENTION_SETUP bg_priority=2 fg_priority=0 background_jobs=%u words=%u iterations=%u rounds=%u warmup=%u compile_cpu_ns=%.0f system_frames=0\n",
        backgrounds,words,steps,rounds,warmup,ns(compileEnd-compileBegin));
    printf("GPU_SUBMISSION_TARGET_SETUP foreground=%s background=default gpu_priorities_unchanged=1\n",foregroundSubmissionQoS?"user_initiated":"default");
    if(completionObservation)puts("GPU_COMPLETION_OBSERVATION_SETUP foreground_only=1 cpu_clock=mach_ticks extra_reports=0 qos_unchanged=1");
    if(completionObservation)printf("GPU_NATIVE_WAITERS_SETUP queue_local=%u global_admission_wakeups=1\n",!globalTokenWaits);
    if(checkpoints)printf("GPU_IB_CHECKPOINT_SETUP background_buffers=1 background_dispatches=%u words_per_dispatch=%u same_command_buffer=1 system_frames=0\n",dispatches,words);
    if(deadline)puts("GPU_PREEMPT_DEADLINE_SETUP background_buffers=1 background_dispatches=1 words=65536 iterations=8192 real_checkpoint_required=1 system_frames=0");
    if(replay)printf("GPU_PREEMPT_REPLAY_SETUP background_buffers=1 background_dispatches=1 words=65536 iterations=8192 atomic_entry_exit=1 duplicate_foreground=%u system_frames=0\n",duplicate);
    for(unsigned round=0;round<rounds;++round) {@autoreleasepool {
        id<MTLCommandBuffer> buffers[maxBackgrounds+1];
        uint32_t seeds[maxBackgrounds+1];const auto encodeBegin=mach_absolute_time();
        if(checkpoints) {
            memset(parametersBuffer.contents,0xa5,parametersBuffer.length);
            auto *parameters=static_cast<uint32_t *>(parametersBuffer.contents)+guard/4;
            for(unsigned dispatch=0;dispatch<dispatches;++dispatch) {
                parameters[dispatch*2]=steps;parameters[dispatch*2+1]=0x601a0033u+round*0x131u+dispatch*0x1701u;
            }
        }
        for(unsigned n=0;n<=backgrounds;++n) {
            const bool front=n==backgrounds;
            memset(outputs[n].contents,0xa5,outputs[n].length);
            if(replay) {
                memset(visits[n].contents,0xa5,visits[n].length);
                memset(static_cast<uint8_t *>(visits[n].contents)+guard,0,(front?256u:words*dispatches)*8);
            }
            seeds[n]=0x601a0033u+round*0x131u+n;
            buffers[n]=[(front?foreground:background) commandBuffer];
            auto encoder=[buffers[n] computeCommandEncoder];if(!encoder)return 1;
            [encoder setComputePipelineState:pipeline];
            if(replay)[encoder setBuffer:visits[n] offset:guard atIndex:2];
            for(unsigned dispatch=0;dispatch<(front?1:dispatches);++dispatch) {
                const uint32_t parameters[]={front?8u:steps,seeds[n]+dispatch*0x1701u};
                [encoder setBuffer:outputs[n] offset:guard+dispatch*words*4 atIndex:0];
                if(checkpoints && !front)[encoder setBuffer:parametersBuffer offset:guard+dispatch*8 atIndex:1];
                else [encoder setBytes:parameters length:sizeof(parameters) atIndex:1];
                [encoder dispatchThreads:MTLSizeMake(front?256u:words,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
                // Deliberately repeat only the short foreground dispatch. The
                // negative control must fail after both real jobs retire.
                if(replay && duplicate && front)[encoder dispatchThreads:MTLSizeMake(256,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
            }
            [encoder endEncoding];
        }
        const auto encodeEnd=mach_absolute_time(),bgCommitBegin=encodeEnd;
        for(unsigned n=0;n<backgrounds;++n)[buffers[n] commit];
        const auto bgCommitEnd=mach_absolute_time();
        [buffers[0] waitUntilScheduled];
        unsigned scheduled=0;for(unsigned n=0;n<backgrounds;++n)if(buffers[n].status>=MTLCommandBufferStatusScheduled)++scheduled;
        const auto frontCommitBegin=mach_absolute_time();[buffers[backgrounds] commit];
        const auto frontCommitEnd=mach_absolute_time();[buffers[backgrounds] waitUntilCompleted];
        const auto frontObservedRetired=mach_absolute_time();
        // Drain every background buffer before validating or recycling storage.
        for(unsigned n=0;n<backgrounds;++n)[buffers[n] waitUntilCompleted];
        for(unsigned n=0;n<=backgrounds;++n) {
            auto cb=buffers[n];
            if(cb.status!=MTLCommandBufferStatusCompleted || !(cb.GPUEndTime>cb.GPUStartTime) || !(cb.GPUStartTime>0)) {
                fprintf(stderr,"Priority workload failed round=%u job=%u: %s\n",round,n,cb.error.localizedDescription.UTF8String);return 1;
            }
            if(n && n<backgrounds && cb.GPUStartTime<buffers[n-1].GPUEndTime)return 1;
            const unsigned count=n==backgrounds?256u:words*dispatches;const auto *data=static_cast<const uint32_t *>(outputs[n].contents);
            for(unsigned at=0;at<outputs[n].length/4;++at) {
                const bool payload=at>=guard/4 && at<guard/4+count;
                const unsigned index=payload?at-guard/4:0;
                const unsigned dispatch=n==backgrounds?0:index/words;
                const uint32_t wanted=payload?expected((n==backgrounds?index:index%words)^(seeds[n]+dispatch*0x1701u),n==backgrounds?8u:steps):0xa5a5a5a5u;
                if(data[at]!=wanted){fprintf(stderr,"Priority readback mismatch round=%u job=%u word=%u\n",round,n,at);return 1;}
                if(payload)++checkedWords;else checkedGuards+=4;
            }
            if(replay) {
                const auto *counts=static_cast<const uint32_t *>(visits[n].contents);
                for(unsigned at=0;at<visits[n].length/4;++at) {
                    const bool payload=at>=guard/4 && at<guard/4+count*2;
                    const uint32_t wanted=payload?1u:0xa5a5a5a5u;
                    if(counts[at]!=wanted) {
                        fprintf(stderr,"GPU_PREEMPT_REPLAY_MISMATCH round=%u job=%u word=%u expected=%u actual=%u payload=%u output_verified=1\n",round,n,at,wanted,counts[at],payload);
                        return 1;
                    }
                    if(payload){if(!((at-guard/4)&1))++checkedInvocations;}else checkedGuards+=4;
                }
            }
        }
        if(checkpoints) {
            const auto *parameters=static_cast<const uint32_t *>(parametersBuffer.contents);
            for(unsigned at=0;at<parametersBuffer.length/4;++at) {
                const bool payload=at>=guard/4 && at<guard/4+dispatches*2;
                const unsigned index=payload?at-guard/4:0;
                const uint32_t wanted=payload?(index&1?seeds[0]+(index/2)*0x1701u:steps):0xa5a5a5a5u;
                if(parameters[at]!=wanted)return 1;
                if(!payload)checkedGuards+=4;
            }
        }
        const double begin=buffers[backgrounds].GPUStartTime,end=buffers[backgrounds].GPUEndTime;
        unsigned completedBefore=0;for(unsigned n=0;n<backgrounds;++n)if(buffers[n].GPUEndTime<=begin)++completedBefore;
        const bool middle=begin>=buffers[0].GPUStartTime && end<=buffers[backgrounds-1].GPUEndTime;
        const double elapsed=ns(frontObservedRetired-frontCommitBegin);
        if(round>=warmup){latency.push_back(elapsed);if(middle)++bracketed;if(elapsed>16666667)++longFrames;}
        // CPU stages overlap GPU execution. These raw intervals must not be summed.
        printf("GPU_CONTENTION_SAMPLE round=%u measured=%u cpu_encode_ns=%.0f bg_commit_ns=%.0f fg_commit_begin_ns=%.0f fg_commit_ns=%.0f fg_observed_retired_ns=%.0f fg_latency_ns=%.0f fg_gpu_begin_ns=%.0f fg_gpu_end_ns=%.0f bg_gpu_begin_ns=%.0f bg_gpu_end_ns=%.0f bg_completed_before_fg=%u bg_scheduled_at_fg_commit=%u bracketed=%u\n",
            round,round>=warmup,ns(encodeEnd-encodeBegin),ns(bgCommitEnd-bgCommitBegin),ns(frontCommitBegin),ns(frontCommitEnd-frontCommitBegin),ns(frontObservedRetired),elapsed,
            begin*1e9,end*1e9,buffers[0].GPUStartTime*1e9,buffers[backgrounds-1].GPUEndTime*1e9,completedBefore,scheduled,middle);
        if(completionObservation) {
            auto buffer=(id<QcomPriorityQueueDiagnostics>)buffers[backgrounds];
            if(![buffers[backgrounds] respondsToSelector:@selector(qcomCompletionObservation)])return 1;
            NSDictionary *observation=[buffer qcomCompletionObservation];
            const auto token=[observation[@"token"] unsignedLongLongValue],entered=[observation[@"poll_entered"] unsignedLongLongValue],
                locked=[observation[@"poll_locked"] unsignedLongLongValue],read=[observation[@"timing_read"] unsignedLongLongValue],
                completed=[observation[@"completed"] unsignedLongLongValue];
            const auto wakes=[observation[@"wake_requests"] unsignedLongLongValue],waits=[observation[@"token_waits"] unsignedLongLongValue];
            if(!token || !entered || entered>locked || locked>read || read>completed || completed>frontObservedRetired)return 1;
            if(!observation[@"queue_local_waits"] || [observation[@"queue_local_waits"] boolValue]==globalTokenWaits)return 1;
            printf("GPU_COMPLETION_OBSERVATION round=%u measured=%u token=%llu poll_entered_ticks=%llu poll_locked_ticks=%llu timing_read_ticks=%llu completed_ticks=%llu api_observed_ticks=%llu wake_requests=%llu token_waits=%llu queue_local_waits=%u\n",
                round,round>=warmup,token,entered,locked,read,completed,(unsigned long long)frontObservedRetired,wakes,waits,!globalTokenWaits);
        }
        fflush(stdout);
    }}
    std::sort(latency.begin(),latency.end());
    auto quantile=[&](unsigned percent){return latency[(latency.size()*percent+99)/100-1];};
    printf("GPU_CONTENTION_DONE samples=%zu p50_ns=%.0f p95_ns=%.0f p99_ns=%.0f over_16_67ms=%u bracketed=%u checked_words=%llu guard_bytes=%llu result=pass system_frame_acceptance=0\n",
        latency.size(),quantile(50),quantile(95),quantile(99),longFrames,bracketed,(unsigned long long)checkedWords,(unsigned long long)checkedGuards);
    if(checkpoints)printf("GPU_IB_CHECKPOINT_DONE samples=%zu bracketed=%u full_readback=pass result=pass in_job_native_switch_requires_history=1\n",latency.size(),bracketed);
    if(replay)printf("GPU_PREEMPT_REPLAY_DONE invocations=%llu entries=1 exits=1 full_readback=pass result=pass in_dispatch_switch_requires_history=1\n",(unsigned long long)checkedInvocations);
    return 0;
}
}
