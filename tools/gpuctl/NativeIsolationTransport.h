// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <errno.h>
#include <time.h>

namespace NativeIsolation {
enum Operation : uint32_t {Hello=1,Run=2,Done=3,Stop=4};
struct Message {
    uint32_t magic=0x5149534f,version=1,operation=Hello,round=0;
    uint32_t pid=0,status=0,source=0,target=0;
    uint64_t queue=0,unique=0,token=0,checked=0,epoch=0;
    uint32_t rejected=0,collisions=0;
};
static_assert(sizeof(Message)==80,"local isolation control protocol");
inline uint64_t nowMS() {
    timespec t{};if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return uint64_t(t.tv_sec)*1000+uint64_t(t.tv_nsec)/1000000;
}
inline bool nonblocking(int fd) {
    const int flags=fcntl(fd,F_GETFL);return flags>=0 && !fcntl(fd,F_SETFL,flags|O_NONBLOCK);
}
// Pipe operations have one absolute deadline, including partial IO/EINTR.
// FDs must be nonblocking so a readiness race cannot remove that bound.
inline bool transfer(int fd,void *data,size_t bytes,bool writing,unsigned timeoutMS) {
    if(fd<0 || !data || !bytes || !timeoutMS || timeoutMS>30000)return false;
    const auto start=nowMS();if(!start)return false;const auto end=start+timeoutMS;
    auto *p=static_cast<unsigned char *>(data);size_t done=0;
    while(done<bytes) {
        const auto now=nowMS();if(!now || now>=end)return false;
        pollfd wait{fd,short(writing?POLLOUT:POLLIN),0};
        const int ready=poll(&wait,1,int(end-now));
        if(ready<0 && errno==EINTR)continue;
        if(ready<=0 || !(wait.revents&(writing?POLLOUT:POLLIN)))return false;
        const auto n=writing?write(fd,p+done,bytes-done):read(fd,p+done,bytes-done);
        if(n<0 && (errno==EINTR || errno==EAGAIN))continue;
        if(n<=0)return false;done+=size_t(n);
    }
    return true;
}
inline bool receive(int fd,Message &out,unsigned timeoutMS=10000) {
    Message value;
    if(!transfer(fd,&value,sizeof(value),false,timeoutMS) || value.magic!=0x5149534f ||
        value.version!=1 || value.operation<Hello || value.operation>Stop)return false;
    out=value;return true;
}
inline bool send(int fd,const Message &value,unsigned timeoutMS=10000) {
    auto copy=value;return transfer(fd,&copy,sizeof(copy),true,timeoutMS);
}
}
