// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "GPUConnection.h"
#include "NativeIsolationTransport.h"
#include <IOKit/IOReturn.h>
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <crt_externs.h>
#include <stdio.h>
#include <initializer_list>

namespace NativeIsolation {
constexpr unsigned Rounds=64,Bytes=16384,Offset=4096,CopyBytes=8192;
struct Session {
    GPU::NativeConnection gpu;
    GPU::Native::QueueData queue{};
    GPU::Native::NotificationData notifications{};
    GPU::Native::ShmemData shmem{};
    GPU::Native::ResourceData resources[2]{};
    GPU::Native::CompletionWindow window;
    uint64_t checked=0,epoch=0;unsigned rejected=0,collisions=0,role=0;
    kern_return_t setup(unsigned owner) {
        role=owner;auto r=gpu.open();
        if(!r)r=gpu.newQueue("Cross-process isolation",queue);
        if(!r)r=gpu.newNotificationQueue(64,notifications);
        if(!r)r=gpu.setNotificationQueue(uint32_t(queue.id),notifications.id);
        if(!r)r=gpu.newShmem(GPU::PageBytes,shmem);
        if(!r)r=replaceResources();return r;
    }
    kern_return_t replaceResources() {
        if(window.pending())return kIOReturnBusy;
        for(auto &resource:resources) {
            if(resource.id){auto r=gpu.deleteResource(resource.id);if(r)return r;resource={};}
            auto r=gpu.newResource(Bytes,resource);if(r)return r;
            if(!resource.cpuAddress)return kIOReturnNotReady;
        }
        return KERN_SUCCESS;
    }
    uint32_t pattern(unsigned round,unsigned resource,unsigned word) const {
        return 0x61000000u^(role<<24)^(round<<16)^(resource<<12)^(word*0x9e3779b9u);
    }
    kern_return_t begin(unsigned round) {
        if(window.pending())return kIOReturnBusy;
        if(round && !(round%8)){auto r=replaceResources();if(r)return r;}
        for(unsigned n=0;n<2;++n) {
            auto *words=reinterpret_cast<uint32_t *>(uintptr_t(resources[n].cpuAddress));
            for(unsigned i=0;i<Bytes/4;++i)words[i]=pattern(round,n,i);
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        const GPU::Command copy{GPU::Copy32,0,(uint64_t(resources[0].id)<<32)|resources[1].id,
            (uint64_t(Offset)<<32)|Offset,CopyBytes,0};
        auto r=gpu.writeCommands(shmem,&copy,1);if(r)return r;
        const auto first=window.issued()+1;
        // Only the explicit pre-Family backpressure status permits retry.
        for(unsigned attempt=0;attempt<1000;++attempt) {
            r=gpu.submit(uint32_t(queue.id),shmem.id,first,first+1);
            if(uint32_t(r)!=GPU::Native::AdmissionDeferredStatus)break;
            if(attempt==999)return kIOReturnTimeout;usleep(1000);
        }
        if(!r && !window.admit(first,first+1))return kIOReturnIOError;
        return r;
    }
    kern_return_t finish(unsigned round) {
        auto r=gpu.waitCompletion(notifications,window,window.issued(),5000);if(r)return r;
        GPU::Native::Timing::Sample timing;
        r=gpu.retiredTiming(queue,window.retired(),timing);if(r)return r;
        if(!timing.epoch || timing.end<=timing.begin || (epoch && epoch!=timing.epoch))return kIOReturnIOError;
        epoch=timing.epoch;__atomic_thread_fence(__ATOMIC_ACQUIRE);
        for(unsigned n=0;n<2;++n) {
            const auto *words=reinterpret_cast<const uint32_t *>(uintptr_t(resources[n].cpuAddress));
            for(unsigned i=0;i<Bytes/4;++i) {
                const unsigned owner=n==1 && i>=Offset/4 && i<(Offset+CopyBytes)/4?0:n;
                if(words[i]!=pattern(round,owner,i))return kIOReturnIOError;++checked;
            }
        }
        return KERN_SUCCESS;
    }
    Message message(Operation operation,unsigned round,kern_return_t status=KERN_SUCCESS) const {
        Message value;value.operation=operation;value.round=round;value.pid=uint32_t(getpid());value.status=uint32_t(status);
        value.source=resources[0].id;value.target=resources[1].id;value.queue=queue.id;value.unique=queue.uniqueID;
        value.token=window.issued();value.checked=checked;value.epoch=epoch;value.rejected=rejected;value.collisions=collisions;return value;
    }
    kern_return_t rejectForeign(const Message &foreign) {
        if(!foreign.queue || !foreign.unique || !foreign.token || foreign.pid==uint32_t(getpid()))return kIOReturnBadArgument;
        collisions+=foreign.source==resources[0].id || foreign.target==resources[1].id;
        GPU::Native::Timing::Sample sample;
        GPU::Native::QueueData other{};other.id=foreign.queue;other.uniqueID=foreign.unique;
        auto r=gpu.retiredTiming(other,foreign.token,sample);
        if(r!=kIOReturnBadArgument && r!=kIOReturnNotFound)return kIOReturnIOError;++rejected;
        for(unsigned submittedOnly=0;submittedOnly<2;++submittedOnly) {
            const auto command=GPU::Native::Dependencies::command({foreign.queue,foreign.unique,foreign.token},submittedOnly!=0);
            r=gpu.writeCommands(shmem,&command,1);if(r)return r;
            const auto first=window.issued()+1;
            r=gpu.submit(uint32_t(queue.id),shmem.id,first,first+1);
            if(!r) {
                // Unexpectedly accepted work is accounted for once, never replayed.
                if(window.admit(first,first+1))(void)gpu.waitCompletion(notifications,window,first+1,5000);
                return kIOReturnIOError;
            }
            if(r!=kIOReturnBadArgument)return r;++rejected;
        }
        return KERN_SUCCESS;
    }
    kern_return_t close() {
        kern_return_t result=KERN_SUCCESS;
        auto record=[&](kern_return_t r){if(!result)result=r;};
        if(queue.id){record(gpu.deleteQueue(uint32_t(queue.id)));queue={};}
        for(auto &resource:resources)if(resource.id){record(gpu.deleteResource(resource.id));resource={};}
        if(shmem.id){record(gpu.deleteShmem(shmem.id));shmem={};}
        if(notifications.id){record(gpu.deleteNotificationQueue(notifications.id));notifications={};}
        gpu.close();return result;
    }
    ~Session(){close();}
};
inline int child() {
    signal(SIGPIPE,SIG_IGN);
    if(!nonblocking(STDIN_FILENO) || !nonblocking(STDOUT_FILENO))return 1;
    Session session;auto status=session.setup(2);
    if(!send(STDOUT_FILENO,session.message(Hello,0,status)) || status)return 1;
    const auto parent=getppid();
    for(unsigned round=0;round<Rounds;++round) {
        Message request;
        if(!receive(STDIN_FILENO,request) || request.operation!=Run || request.round!=round ||
            request.pid!=uint32_t(parent) || request.status)return 1;
        status=session.begin(round);
        if(!status)status=session.finish(round);
        if(!status)status=session.rejectForeign(request);
        if(!send(STDOUT_FILENO,session.message(Done,round,status)) || status)return 1;
    }
    Message stop;
    if(!receive(STDIN_FILENO,stop) || stop.operation!=Stop || stop.round!=Rounds || stop.pid!=uint32_t(parent))return 1;
    status=session.close();Message result;result.operation=Stop;result.round=Rounds;result.pid=uint32_t(getpid());result.status=uint32_t(status);
    return send(STDOUT_FILENO,result) && !status?0:1;
}
inline int run(const char *executable) {
    if(!executable || executable[0]!='/')return 2;
    // Only this test's child is signalled on failure. No files are created.
    auto prior=signal(SIGPIPE,SIG_IGN);int input[2]={-1,-1},output[2]={-1,-1};pid_t pid=-1;
    Session session;auto status=session.setup(1);const char *stage="setup";unsigned passed=0;Message reply;
    if(!status && (pipe(input) || pipe(output)))status=kIOReturnNoResources;
    if(!status)for(int fd:{input[0],input[1],output[0],output[1]})
        if(fcntl(fd,F_SETFD,FD_CLOEXEC) || !nonblocking(fd)){status=kIOReturnIOError;break;}
    posix_spawn_file_actions_t actions;bool actionsReady=false;
    if(!status) {
        stage="spawn";int error=posix_spawn_file_actions_init(&actions);actionsReady=!error;
        if(!error)error=posix_spawn_file_actions_adddup2(&actions,input[0],STDIN_FILENO);
        if(!error)error=posix_spawn_file_actions_adddup2(&actions,output[1],STDOUT_FILENO);
        char *arguments[]={const_cast<char *>(executable),const_cast<char *>("native-process-isolation-child"),nullptr};
        if(!error)error=posix_spawn(&pid,executable,&actions,nullptr,arguments,*_NSGetEnviron());
        if(error){fprintf(stderr,"GPU_PROCESS_ISOLATION spawn_errno=%d\n",error);status=kIOReturnError;}
    }
    if(actionsReady)posix_spawn_file_actions_destroy(&actions);
    if(input[0]>=0){::close(input[0]);input[0]=-1;}if(output[1]>=0){::close(output[1]);output[1]=-1;}
    if(!status) {
        stage="hello";
        if(!receive(output[0],reply,30000) || reply.operation!=Hello || reply.pid!=uint32_t(pid) ||
            reply.pid==uint32_t(getpid()) || !reply.source || !reply.target || !reply.queue || !reply.unique)status=kIOReturnIOError;
        else if(reply.status)status=kern_return_t(reply.status);
    }
    for(unsigned round=0;round<Rounds && !status;++round) {
        stage="parent-submit";status=session.begin(round);
        if(!status) {
            stage="child-exchange";
            if(!send(input[1],session.message(Run,round)))status=kIOReturnIOError;
            // Parent work has been admitted before the child's independent work.
            // Readback waits for real Family retirement on both processes.
            const auto own=session.finish(round);if(!status)status=own;
            if(!status && (!receive(output[0],reply) || reply.operation!=Done || reply.round!=round ||
                reply.pid!=uint32_t(pid)))status=kIOReturnIOError;
            if(!status && reply.status)status=kern_return_t(reply.status);
            if(!status && (reply.checked!=uint64_t(round+1)*Bytes/2 || reply.rejected!=3*(round+1) ||
                reply.epoch!=session.epoch))status=kIOReturnIOError;
        }
        if(!status){stage="foreign-owner";status=session.rejectForeign(reply);}
        if(!status)++passed;
    }
    const auto ownChecked=session.checked,foreignChecked=reply.checked,epoch=session.epoch;
    const auto rejected=session.rejected+reply.rejected,collisions=session.collisions+reply.collisions;
    if(!status) {
        stage="close-child";
        if(!send(input[1],session.message(Stop,Rounds)) || !receive(output[0],reply) ||
            reply.operation!=Stop || reply.round!=Rounds || reply.pid!=uint32_t(pid) || reply.status)status=kIOReturnIOError;
    }
    const auto cleanup=session.close();if(!status)status=cleanup;
    for(int fd:{input[0],input[1],output[0],output[1]})if(fd>=0)::close(fd);
    int childStatus=0;bool reaped=false;
    if(pid>0) {
        if(status)kill(pid,SIGTERM);
        const auto deadline=nowMS()+10000;
        do {
            const auto result=waitpid(pid,&childStatus,WNOHANG);
            if(result==pid){reaped=true;break;}
            if(result<0 && errno!=EINTR)break;
            usleep(1000);
        } while(nowMS()<deadline);
        if(!reaped){kill(pid,SIGKILL);while(waitpid(pid,&childStatus,0)<0 && errno==EINTR){};status=kIOReturnTimeout;}
        if(!status && (!WIFEXITED(childStatus) || WEXITSTATUS(childStatus)))status=kIOReturnIOError;
    }
    signal(SIGPIPE,prior);
    printf("GPU_PROCESS_ISOLATION status=0x%x stage=%s parent_pid=%u child_pid=%d rounds=%u checked_words=%llu foreign_rejections=%u resource_id_collisions=%u epoch=%llu resource_generations=8 per_process_jobs=64 fault_injected=0 display_measured=0\n",
        status,status?stage:"complete",unsigned(getpid()),pid,passed,(unsigned long long)(ownChecked+foreignChecked),rejected,collisions,(unsigned long long)epoch);
    return status?1:0;
}
}
